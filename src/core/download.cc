#include "config.h"

#include "core/download.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <list>
#include <torrent/exceptions.h>
#include <torrent/rate.h>
#include <torrent/runtime/download_manager.h>
#include <torrent/torrent.h>
#include <torrent/tracker/tracker.h>
#include <torrent/data/file.h>
#include <torrent/data/file_list.h>
#include <torrent/utils/file_stat.h>

#include "rpc/parse_commands.h"

#include "control.h"
#include "core/manager.h"
#include "core/view.h"
#include "globals.h"
#include "session/session_manager.h"

namespace {

std::filesystem::path
normalize_directory(const std::string& path) {
  std::error_code error;

  auto absolute = std::filesystem::absolute(expand_path(path), error);

  if (error)
    throw torrent::input_error("Cannot resolve absolute path: '" + path + "'.");

  auto result = std::filesystem::weakly_canonical(absolute, error);

  if (error)
    throw torrent::input_error("Cannot resolve canonical path: '" + path + "'.");

  if (result != result.root_path() && result.filename().empty())
    result = result.parent_path();

  return result;
}

bool
contains_directory(const std::filesystem::path& parent, const std::filesystem::path& child) {
  return std::mismatch(parent.begin(), parent.end(), child.begin(), child.end()).first == parent.end();
}

void
validate_directory(const std::string& path, bool is_multi_file) {
  if (path.empty() || path.find('\0') != std::string::npos)
    throw torrent::input_error("Invalid download directory, cannot be empty or contain null characters.");

  auto* home = std::getenv("HOME");

  struct directory_entry {
    std::string path;
    bool        include_children;
    bool        allow_single_file{};
  };

  const std::array<directory_entry, 16> protected_directories{{
      // These implicitly protect root.
      {"/etc",   true},
      {"/boot",  true},
      {"/dev",   true},
      {"/proc",  true},
      {"/sys",   true},
      {"/usr",   true},
      {"/run",   true},
      {"/bin",   true},
      {"/sbin",  true},
      {"/lib",   true},
      {"/lib64", true},

      {session_thread::session_path(), true},
      {control->core()->magnet_path(), true},

      {rpc::call_command_string("directory.default"), false, true},

      {home != nullptr ? home : "", false}
    }};

  auto directory = normalize_directory(path);

  for (const auto& [protected_path, include_children, allow_single_file] : protected_directories) {
    if (protected_path.empty())
      continue;

    auto protected_directory = normalize_directory(protected_path);

    if (allow_single_file && !is_multi_file && directory == protected_directory)
      continue;

    if (contains_directory(directory, protected_directory))
      throw torrent::input_error("Download directory is protected: '" + protected_path + "'.");

    if (include_children && contains_directory(protected_directory, directory))
      throw torrent::input_error("Download directory is a child of a protected directory: '" + protected_path + "'.");
  }
}

}

namespace core {

Download::Download(download_type d)
  : m_download(d) {

  m_download.info()->signal_tracker_success().push_back(std::bind(&Download::receive_tracker_msg, this, ""));
  m_download.info()->signal_tracker_failed().push_back(std::bind(&Download::receive_tracker_msg, this, std::placeholders::_1));
}

Download::~Download() {
  if (!m_download.is_valid())
    return;

  m_download = download_type();
}

bool
Download::is_finished_with_selected() const {
  const auto& rtorrent = m_download.bencode()->get_key("rtorrent");

  // The hash check on completion clears the bitfield.
  if (rtorrent.get_key_value("hashing") == variable_hashing_last)
    return true;

  return data()->is_partially_done() || rtorrent.get_key_value("complete") != 0;
}

uint32_t
Download::priority() {
  return bencode()->get_key("rtorrent").get_key_value("priority");
}

void
Download::set_priority(uint32_t p) {
  p %= 4;

  // Seeding torrents get half the priority of unfinished torrents.
  if (!is_done())
    torrent::runtime::download_manager()->set_priority(m_download, p * p * 2);
  else
    torrent::runtime::download_manager()->set_priority(m_download, p * p);

  bencode()->get_key("rtorrent").insert_key("priority", (int64_t)p);
}

uint32_t
Download::connection_list_size() const {
  return m_download.connection_list()->size();
}

void
Download::receive_tracker_msg(std::string msg) {
  if (msg.empty()) {
    m_message.clear();
    return;
  }

  const auto working_tracker = m_download.c_tracker_controller().c_find_if([](const auto& tracker) {
      const auto state = tracker.state();
      return tracker.type() != torrent::TRACKER_DHT && state.is_in_use() && state.failed_counter() == 0;
    });

  if (!working_tracker.is_valid())
    m_message = "Tracker: [" + msg + "]";
}

float
Download::distributed_copies() const {
  const uint8_t* avail = m_download.chunks_seen();
  const torrent::Bitfield* bitfield = m_download.file_list()->bitfield();

  if (avail == NULL)
    return 0;

  int minAvail = std::numeric_limits<uint8_t>::max();
  int num = 0;

  for (uint32_t i = m_download.file_list()->size_chunks(); i-- > 0; ) {
    int totAvail = (int)avail[i] + bitfield->get(i);
    if (totAvail == minAvail) {
      num++;
    } else if (totAvail < minAvail) {
      minAvail = totAvail;
      num = 1;
    }
  }

  return minAvail + 1 - bitfield->is_all_set() - (float)num / m_download.file_list()->size_chunks();
}

void
Download::set_throttle_name(const std::string& name) {
  if (m_download.info()->is_active())
    throw torrent::input_error("Cannot set throttle on active download.");

  auto throttles = control->core()->get_throttle(name);

  m_download.set_upload_throttle(throttles.first);
  m_download.set_download_throttle(throttles.second);

  m_download.bencode()->get_key("rtorrent").insert_key("throttle_name", name);
}

std::string
Download::make_base_directory(const std::string& path) const {
  if (!m_download.file_list()->is_multi_file())
    return path;

  if (path.empty() || path.back() == '/')
    return path + m_download.info()->name_sanitized();

  return path + "/" + m_download.info()->name_sanitized();
}

void
Download::set_directory(const std::string& path) {
  set_base_directory(path.empty() ? path : make_base_directory(path));
}

void
Download::set_initial_directory(const std::string& path) {
  set_initial_base_directory(make_base_directory(path));
}

void
Download::set_base_directory(const std::string& path) {
  View::check_unlocked();

  auto* file_list = m_download.file_list();
  validate_directory(path, file_list->is_multi_file());

  // If the download is open, hashed and has completed chunks make
  // sure to verify that the download files are still present.
  //
  // This should ensure that no one tries to set the destination
  // directory 'after' moving files. In cases where the user wants to
  // override this behavior the download must first be closed or
  // 'd.directory_base.set' may be used.

  torrent::utils::FileStat file_stat;

  if (is_hash_checked() && file_list->completed_chunks() != 0 &&

      (file_list->is_multi_file() ?
       !file_list->is_root_dir_created() :
       !file_stat.update(file_list->front()->frozen_path().str()))) {

    set_message("Cannot change the directory of an open download after the files have been moved.");
    control->core()->download_list()->close_directly(this);

    throw torrent::input_error("Cannot change the directory of an open download after the files have been moved.");
  }

  if (!control->core()->download_list()->close_files(this))
    throw torrent::input_error("Cannot change the directory after a download callback changed its state.");

  set_initial_base_directory(path);
}

void
Download::set_initial_base_directory(const std::string& path) {
  m_download.file_list()->set_root_dir(expand_path(path));
  bencode()->get_key("rtorrent").insert_key("directory", path);
}

}
