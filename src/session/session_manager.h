#ifndef RTORRENT_SESSION_SESSION_MANAGER_H
#define RTORRENT_SESSION_SESSION_MANAGER_H

#include <atomic>
#include <condition_variable>
#include <deque>
#include <future>
#include <map>
#include <cstdint>
#include <sys/types.h>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>
#include <torrent/common.h>

class Control;
class TestSessionManager;

namespace core {
class Download;
}

namespace utils {
class Lockfile;
}

namespace session {

class ThreadSession;

struct SaveRequest {
  core::Download*                    download;
  std::string                        path;
  std::unique_ptr<std::stringstream> torrent_stream;
  std::unique_ptr<std::stringstream> rtorrent_stream;
  std::unique_ptr<std::stringstream> libtorrent_stream;
};

class SessionManager {
public:
  typedef std::unique_ptr<std::stringstream> stream_ptr;

  // TODO: This should depend on max open sockets / be configurable.

  constexpr static int max_concurrent_requests   = 16;
  constexpr static int max_concurrent_processing = 16;
  constexpr static int max_cleanup_processing    = 64;

  SessionManager(torrent::system::Thread* thread);
  ~SessionManager();

  bool                is_used() const;

  std::string         path() const;
  void                set_path(std::string path);

  bool                use_fsyncdisk() const;
  void                set_use_fsyncdisk(bool use_fsyncdisk);

  bool                use_lock() const;
  void                set_use_lock(bool use_lock);

  int                 umask() const;
  void                set_umask(int64_t umask);
  mode_t              file_mode() const;
  mode_t              file_mode(mode_t mode) const;

  void                save_full_download(core::Download* download);
  void                save_full_download_or_throw(core::Download* download);
  void                save_resume_download(core::Download* download);
  void                save_resume_download_or_throw(core::Download* download);
  void                remove_download(core::Download* download);

protected:
  friend class ::Control;
  friend class ThreadSession;
  friend class ::TestSessionManager;

  void                save_download(core::Download* download, bool skip_static);

  void                start();
  void                cleanup();

  void                flush_all_pending_builds();
  void                flush_shutdown_saves();

private:
  void                callback_pending_builds();
  void                callback_save_request();
  void                callback_finished_saves();

  void                process_pending_builds(bool is_flushing);
  void                process_save_request();
  bool                process_next_save_request_unsafe();
  void                process_finished_saves();

  // Requires a higher number of open sockets, and should only be used during shutdown.
  void                flush_all_and_wait_unsafe(std::unique_lock<std::mutex>& lock);

  bool                replace_save_request_unsafe(SaveRequest& download);
  bool                remove_completely_unsafe(core::Download* download, std::unique_lock<std::mutex>& lock);

  using ProcessingSave = std::pair<std::future<int>, SaveRequest>;

  void                consume_finished_save_unsafe(ProcessingSave& request);
  void                report_storage_error_unsafe(const std::string& what);

  torrent::system::Thread*     m_thread;
  torrent::system::callback_id m_callback_id;

  bool                         m_freeze_info{};
  std::string                  m_path;
  bool                         m_use_fsyncdisk{true};
  bool                         m_use_lock{true};
  int                          m_umask{};

  align_cacheline

  std::atomic<bool>            m_active{};

  align_cacheline

  std::mutex                   m_mutex;

  std::deque<SaveRequest>      m_save_requests;
  std::atomic<size_t>          m_save_request_counter{};
  std::map<std::string, ProcessingSave> m_processing_saves;
  std::atomic<size_t>          m_processing_save_counter{};
  std::condition_variable      m_finished_condition;
  std::vector<ProcessingSave>  m_finished_saves;

  std::atomic<bool>            m_callback_scheduled_process_pending_builds{};
  std::atomic<bool>            m_callback_scheduled_process_saves_request{};
  std::atomic<bool>            m_callback_scheduled_process_finished_saves{};

  std::unique_ptr<utils::Lockfile> m_lockfile;

  std::chrono::microseconds    m_last_storage_error_message{};
  unsigned int                 m_ignored_storage_error_count{};

  // Pending builds are only ever locked by main thread.
  std::mutex                   m_pending_builds_mutex;
  std::deque<core::Download*>  m_pending_builds;
};

inline bool        SessionManager::is_used() const            { return !m_path.empty(); }
inline std::string SessionManager::path() const               { return m_path; }
inline bool        SessionManager::use_fsyncdisk() const      { return m_use_fsyncdisk; }
inline bool        SessionManager::use_lock() const           { return m_use_lock; }
inline int         SessionManager::umask() const              { return m_umask; }
inline void        SessionManager::flush_all_pending_builds() { process_pending_builds(true); }

} // namespace session

#endif // RTORRENT_SESSION_SESSION_MANAGER_H
