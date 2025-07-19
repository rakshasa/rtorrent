// DownloadFactory queues ordinary loads so settings can change while
// a torrent is loading. Session files are restored during startup.

#ifndef RTORRENT_CORE_DOWNLOAD_FACTORY_H
#define RTORRENT_CORE_DOWNLOAD_FACTORY_H

#include <functional>
#include <iosfwd>
#include <memory>

#include <torrent/object.h>
#include <torrent/system/callbacks.h>

#include "http_queue.h"

namespace core {

class Download;
class Manager;

class DownloadFactory {
public:
  typedef std::function<void ()> slot_void;
  typedef std::vector<std::string> command_list_type;

  // Do not destroy this object while it is in a HttpQueue.
  DownloadFactory(Manager* m);
  ~DownloadFactory();

  // Calling of receive_load() is delayed so you can change whatever
  // you want without fear of the slots being triggered as you call
  // load() or commit().
  void                load(const std::string& uri);
  void                load_raw_data(const std::string& input);
  void                commit();

  // Load and commit a local session file synchronously. The finished slot
  // may delete the factory even when reading the file fails.
  void                load_session(const std::string& path);

  command_list_type&         commands()     { return m_commands; }
  torrent::Object::map_type& variables()    { return m_variables; }

  bool                get_session() const   { return m_session; }

  void                set_edited(bool v)    { m_edited = v; }

  bool                get_start() const     { return m_start; }
  void                set_start(bool v)     { m_start = v; }

  bool                get_init_load() const { return m_initLoad; }
  void                set_init_load(bool v) { m_initLoad = v; }

  bool                print_log() const     { return m_printLog; }
  void                set_print_log(bool v) { m_printLog = v; }

  void                slot_finished(slot_void s) { m_slot_finished = s; }

private:
  void                receive_load();
  void                receive_load_file();
  void                receive_loaded();
  void                receive_commit();
  void                receive_success();
  void                receive_failed(const std::string& msg);

  void                log_created(Download* download, torrent::Object* rtorrent);

  void                initialize_rtorrent(Download* download, torrent::Object* rtorrent);

  Manager*                       m_manager;
  std::shared_ptr<std::iostream> m_stream;
  torrent::Object*               m_object{};

  bool                m_commited{};
  bool                m_loaded{};

  std::string         m_uri;
  bool                m_session{};
  bool                m_edited{};
  bool                m_start{};
  bool                m_printLog{true};
  bool                m_isFile{};
  bool                m_initLoad{};

  command_list_type         m_commands;
  torrent::Object::map_type m_variables;

  slot_void                    m_slot_finished;
  torrent::system::callback_id m_callback_id{torrent::system::make_callback_id()};
};

bool is_network_uri(const std::string& uri);
bool is_magnet_uri(const std::string& uri);

}

#endif
