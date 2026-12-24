#include "config.h"

#include "download_storer.h"

#include <cerrno>
#include <fcntl.h>
#include <fstream>
#include <sys/stat.h>
#include <unistd.h>
#include <torrent/exceptions.h>
#include <torrent/object.h>
#include <torrent/object_stream.h>
#include <torrent/utils/log.h>
#include <torrent/utils/resume.h>
#include <torrent/utils/string_manip.h>

#include "globals.h"
#include "core/download.h"
#include "utils/directory.h"

// O_DIRECTORY makes the open refuse anything that is not a directory. A
// platform that does not define it still gets the read-only directory
// handle fsync needs, so fall back to no extra flag.
#ifndef O_DIRECTORY
#define O_DIRECTORY 0
#endif

namespace session {

DownloadStorer::DownloadStorer(core::Download* download)
  : m_download(download) {
}

void
DownloadStorer::build_streams(bool skip_static) {
  auto* download = m_download->download();

  auto& resume_base   = download->bencode()->get_key("libtorrent_resume");
  auto& rtorrent_base = download->bencode()->get_key("rtorrent");

  rtorrent_base.insert_key("chunks_done",      download->file_list()->completed_chunks());
  rtorrent_base.insert_key("chunks_wanted",    download->data()->wanted_chunks());
  rtorrent_base.insert_key("total_uploaded",   m_download->info()->up_rate()->total());
  rtorrent_base.insert_key("total_downloaded", m_download->info()->down_rate()->total());

  // Don't save for completed torrents when we've cleared the uncertain_pieces.
  torrent::resume_save_progress(*download, resume_base);
  torrent::resume_save_uncertain_pieces(*download, resume_base);

  torrent::resume_save_statistics(*download, resume_base);

  torrent::resume_save_addresses(*download, resume_base);
  torrent::resume_save_file_priorities(*download, resume_base);
  torrent::resume_save_tracker_settings(*download, resume_base);

  // Temp fixing of all flags, move to a better place:
  resume_base.set_flags(torrent::Object::flag_session_data);
  rtorrent_base.set_flags(torrent::Object::flag_session_data);

  auto torrent_stream  = std::unique_ptr<std::stringstream>();
  auto resume_stream   = std::make_unique<std::stringstream>();
  auto rtorrent_stream = std::make_unique<std::stringstream>();

  if (!skip_static) {
    torrent_stream = std::make_unique<std::stringstream>();
    torrent::object_write_bencode(&*torrent_stream, m_download->bencode(), torrent::Object::flag_session_data);

    if (!torrent_stream->good())
      throw torrent::internal_error("DownloadStorer::build_streams() failed to write torrent stream.");
  }

  torrent::object_write_bencode(&*resume_stream, &resume_base, 0);

  if (!resume_stream->good())
    throw torrent::internal_error("DownloadStorer::build_streams() failed to write resume stream.");

  torrent::object_write_bencode(&*rtorrent_stream, &rtorrent_base, 0);

  if (!rtorrent_stream->good())
    throw torrent::internal_error("DownloadStorer::build_streams() failed to write rtorrent stream.");

  m_torrent_stream    = std::move(torrent_stream);
  m_rtorrent_stream   = std::move(rtorrent_stream);
  m_libtorrent_stream = std::move(resume_stream);
}

std::string
DownloadStorer::build_path(const std::string& session_path) {
  if (session_path.empty())
    throw torrent::internal_error("DownloadStorer::build_path() called with empty session path.");

  if (session_path.back() != '/')
    throw torrent::internal_error("DownloadStorer::build_path() session path missing trailing slash.");

  return session_path + torrent::utils::transform_to_hex_str(m_download->info()->info_hash()) + ".torrent";
}

void
DownloadStorer::unlink_files(const std::string& session_path) {
  auto base_path = build_path(session_path);

  auto torrent_path    = base_path;
  auto libtorrent_path = base_path + ".libtorrent_resume";
  auto rtorrent_path   = base_path + ".rtorrent";
  auto metadata_path   = base_path + ".meta";

  ::unlink(libtorrent_path.c_str());
  ::unlink(rtorrent_path.c_str());
  ::unlink(torrent_path.c_str());
  ::unlink(metadata_path.c_str());
}

namespace {

bool
is_correct_format(const std::string& f) {
  if (f.size() != 48 || f.substr(40) != ".torrent")
    return false;

  for (std::string::const_iterator itr = f.begin(); itr != f.end() - 8; ++itr)
    if (!(*itr >= '0' && *itr <= '9') &&
        !(*itr >= 'A' && *itr <= 'F'))
      return false;

  return true;
}

int
save_stream(const std::string& path, bool use_fsyncdisk, mode_t file_mode, const std::stringstream& stream) {
  // Remove any leftover temporary file first so that O_EXCL only ever fails on
  // an entry that appeared after the unlink, and O_NOFOLLOW keeps a symlink
  // planted in the session directory from redirecting the write.
  if (::unlink(path.c_str()) == -1 && errno != ENOENT)
    throw torrent::storage_error("failed to remove stale file : " + path);

  // TODO: If we cannot open more files, wait for some to finish and try again.
  int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);

  if (fd < 0)
    throw torrent::storage_error("failed to open file for writing : " + path);

  // open() applies the process umask, so set the configured mode explicitly.
  // If adjustment is unavailable, keep the restrictive file and save its data.
  int mode_error = 0;

  if (file_mode != 0 && ::fchmod(fd, file_mode) == -1)
    mode_error = errno;

  const auto  data      = stream.view();
  std::size_t remaining = data.size();
  const char* cursor    = data.data();

  while (remaining != 0) {
    ssize_t result = ::write(fd, cursor, remaining);

    if (result == -1) {
      if (errno == EINTR)
        continue;

      ::close(fd);
      throw torrent::storage_error("failed to write stream to file : " + path);
    }

    cursor    += result;
    remaining -= result;
  }

  if (use_fsyncdisk) {
#ifdef __APPLE__
    int sync_result = ::fsync(fd);
#else
    int sync_result = ::fdatasync(fd);
#endif

    if (sync_result == -1) {
      ::close(fd);
      throw torrent::storage_error("failed to sync file to disk : " + path);
    }
  }

  // A full disk may only be seen when the descriptor is closed.
  if (::close(fd) == -1)
    throw torrent::storage_error("failed to close file descriptor : " + path);

  return mode_error;
}

void
sync_directory_of(const std::string& path) {
  auto separator = path.rfind('/');
  auto directory = separator == std::string::npos ? std::string(".") :
                   separator == 0                 ? std::string("/") : path.substr(0, separator);

  int fd = ::open(directory.c_str(), O_RDONLY | O_DIRECTORY);

  if (fd < 0)
    throw torrent::storage_error("failed to open session directory for sync : " + directory);

  if (::fsync(fd) == -1) {
    ::close(fd);
    throw torrent::storage_error("failed to sync session directory : " + directory);
  }

  if (::close(fd) == -1)
    throw torrent::storage_error("failed to close session directory : " + directory);
}

} // namespace anonymous

int
DownloadStorer::save_and_move_streams(const std::string& path, bool use_fsyncdisk, mode_t file_mode,
                                       const std::stringstream* torrent_stream,
                                       const std::stringstream* rtorrent_stream,
                                       const std::stringstream* libtorrent_stream) {
  auto torrent_path    = path;
  auto libtorrent_path = path + ".libtorrent_resume";
  auto rtorrent_path   = path + ".rtorrent";
  int  mode_error      = 0;

  if (torrent_stream)
    mode_error = save_stream(torrent_path + ".new", use_fsyncdisk, file_mode, *torrent_stream);

  int libtorrent_error = save_stream(libtorrent_path + ".new", use_fsyncdisk, file_mode, *libtorrent_stream);
  int rtorrent_error   = save_stream(rtorrent_path + ".new", use_fsyncdisk, file_mode, *rtorrent_stream);

  if (mode_error == 0)
    mode_error = libtorrent_error != 0 ? libtorrent_error : rtorrent_error;

  if (torrent_stream) {
    if (::rename((torrent_path + ".new").c_str(), torrent_path.c_str()) == -1)
      throw torrent::storage_error("failed to rename torrent file : " + torrent_path);
  }

  if (::rename((libtorrent_path + ".new").c_str(), libtorrent_path.c_str()) == -1)
    throw torrent::storage_error("failed to rename libtorrent resume file : " + libtorrent_path);

  if (::rename((rtorrent_path + ".new").c_str(), rtorrent_path.c_str()) == -1)
    throw torrent::storage_error("failed to rename rtorrent resume file : " + rtorrent_path);

  // Syncing the files themselves does not persist the renames; the directory
  // holding them has to be synced for the new names to survive a crash.
  if (use_fsyncdisk)
    sync_directory_of(path);

  return mode_error;
}

utils::Directory
DownloadStorer::get_formated_entries(const std::string& session_path) {
  if (session_path.empty())
    return utils::Directory();

  utils::Directory d(session_path);

  if (!d.update(utils::Directory::update_hide_dot))
    throw torrent::storage_error("session::DownloadStorer::update() could not open session directory: " + session_path);

  d.erase(std::remove_if(d.begin(), d.end(), [](auto& entry) { return !is_correct_format(entry.s_name); }), d.end());
  return d;
}

} // namespace session
