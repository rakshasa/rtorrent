#include "config.h"

#include "core/download.h"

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

void
Download::set_directory(const std::string& path) {
  if (!m_download.file_list()->is_multi_file())
    return set_base_directory(path);

  if (path.empty() || *path.rbegin() == '/')
    return set_base_directory(path + m_download.info()->name_sanitized());

  set_base_directory(path + "/" + m_download.info()->name_sanitized());
}

void
Download::set_base_directory(const std::string& path) {
  View::check_unlocked();

  // If the download is open, hashed and has completed chunks make
  // sure to verify that the download files are still present.
  //
  // This should ensure that no one tries to set the destination
  // directory 'after' moving files. In cases where the user wants to
  // override this behavior the download must first be closed or
  // 'd.directory_base.set' may be used.

  torrent::utils::FileStat file_stat;
  torrent::FileList*       file_list = m_download.file_list();

  if (is_hash_checked() && file_list->completed_chunks() != 0 &&

      (file_list->is_multi_file() ?
       !file_list->is_root_dir_created() :
       !file_stat.update(file_list->front()->frozen_path().str()))) {

    set_message("Cannot change the directory of an open download after the files have been moved.");
    control->core()->download_list()->close_directly(this);

    throw torrent::input_error("Cannot change the directory of an open download after the files have been moved.");
  }

  control->core()->download_list()->close_files(this);
  file_list->set_root_dir(expand_path(path));

  bencode()->get_key("rtorrent").insert_key("directory", path);
}

}
