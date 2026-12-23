#ifndef RTORRENT_CORE_DHT_MANAGER_H
#define RTORRENT_CORE_DHT_MANAGER_H

#include <torrent/object.h>
#include <torrent/system/scheduler.h>
#include <torrent/tracker/dht_controller.h>

class TestCommandTracker;

namespace core {

class DhtManager {
public:
  static constexpr int dht_disable = 0;
  static constexpr int dht_off     = 1;
  static constexpr int dht_auto    = 2;
  static constexpr int dht_on      = 3;

  ~DhtManager();

  void                load_dht_cache();
  void                save_dht_cache();
  torrent::Object     dht_statistics();

  void                start_dht();
  void                stop_dht();
  void                auto_start()                 { if (m_start == dht_auto) start_dht(); }

  void                set_mode_by_user(const std::string& arg);
  void                set_mode_directly(unsigned int mode);

  void                set_auto_if_untouched_and_has_session();

private:
  friend class ::TestCommandTracker;

  struct protocol_log_state {
    torrent::tracker::DhtController::protocol_statistics_type previous{};
    bool                unreachable{};
    bool                warned{};
  };

  static constexpr int dht_settings_num = 4;
  static const char*   dht_settings[dht_settings_num];

  void                update();
  bool                log_statistics(bool force);
  bool                log_statistics(bool force, const torrent::tracker::DhtController::statistics_type& stats);
  bool                log_protocol_statistics(bool force, const char* family,
                                              const torrent::tracker::DhtController::protocol_statistics_type& stats,
                                              protocol_log_state& state);

  protocol_log_state  m_log_v4{};
  protocol_log_state  m_log_v6{};

  torrent::system::SchedulerEntry m_update_timeout;
  torrent::system::SchedulerEntry m_stop_timeout;

  bool                m_set_by_user{};
  int                 m_start{dht_off};
};

}

#endif
