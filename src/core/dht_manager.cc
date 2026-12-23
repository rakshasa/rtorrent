#include "config.h"

#include "dht_manager.h"

#include <fstream>
#include <sstream>
#include <sys/stat.h>
#include <torrent/exceptions.h>
#include <torrent/object.h>
#include <torrent/object_stream.h>
#include <torrent/rate.h>
#include <torrent/runtime/network_manager.h>
#include <torrent/runtime/runtime.h>
#include <torrent/tracker/dht_controller.h>
#include <torrent/utils/log.h>

#include "control.h"
#include "download.h"
#include "globals.h"
#include "manager.h"
#include "rpc/parse_commands.h"
#include "session/session_manager.h"

#define LT_LOG(log_fmt, ...)                                            \
  lt_log_print(torrent::LOG_DHT_CONTROLLER, "dht_manager : " log_fmt, __VA_ARGS__);

#define LT_LOG_ERROR(log_fmt, ...)                                      \
  lt_log_print(torrent::LOG_DHT_ERROR, "dht_manager : " log_fmt, __VA_ARGS__);

namespace core {

const char* DhtManager::dht_settings[dht_settings_num] = { "disable", "off", "auto", "on" };

DhtManager::~DhtManager() {
  torrent::this_thread::scheduler()->erase(&m_update_timeout);
  torrent::this_thread::scheduler()->erase(&m_stop_timeout);
}

void
DhtManager::load_dht_cache() {
  if (m_start == dht_disable || !session_thread::manager()->is_used()) {
    LT_LOG("ignoring cache file", 0);
    return;
  }

  auto cache_filename = session_thread::manager()->path() + "rtorrent.dht_cache";
  auto cache_stream   = std::fstream(cache_filename.c_str(), std::ios::in | std::ios::binary);

  torrent::Object cache = torrent::Object::create_map();

  if (cache_stream.is_open()) {
    cache_stream >> cache;

    // If the cache file is corrupted we will just discard it with an
    // error message.
    if (cache_stream.fail()) {
      LT_LOG_ERROR("cache file corrupted, discarding (path:%s)", cache_filename.c_str());
      cache = torrent::Object::create_map();
    } else {
      LT_LOG("cache file read (path:%s)", cache_filename.c_str());
    }

  } else {
    LT_LOG("could not open cache file (path:%s)", cache_filename.c_str());
  }

  try {
    torrent::runtime::network_manager()->dht_controller()->initialize(cache);

  } catch (const torrent::base_error& e) {
    LT_LOG_ERROR("cache file rejected, discarding (path:%s errmsg:%s)", cache_filename.c_str(), e.what());

    torrent::runtime::network_manager()->dht_controller()->initialize(torrent::Object::create_map());
  }

  if (m_start == dht_on)
    start_dht();
}

void
DhtManager::start_dht() {
  torrent::this_thread::scheduler()->erase(&m_stop_timeout);

  if (!torrent::runtime::network_manager()->is_dht_valid()) {
    LT_LOG("server start skipped, manager is uninitialized", 0);
    return;
  }

  if (torrent::runtime::network_manager()->is_dht_active()) {
    LT_LOG("server start skipped, already active", 0);
    return;
  }

  if (!torrent::runtime::network_manager()->dht_controller()->start()) {
    m_start = dht_off;
    return;
  }

  torrent::runtime::network_manager()->dht_controller()->reset_statistics();

  m_update_timeout.slot() = std::bind(&DhtManager::update, this);

  torrent::this_thread::scheduler()->wait_for_ceil_seconds(&m_update_timeout, 60s);

  m_dhtPrevCycle = 0;
  m_dhtPrevQueriesSent = 0;
  m_dhtPrevQueriesRetried = 0;
  m_dhtPrevRepliesReceived = 0;
  m_dhtPrevQueriesReceived = 0;
  m_dhtPrevBytesUp = 0;
  m_dhtPrevBytesDown = 0;
}

void
DhtManager::stop_dht() {
  torrent::this_thread::scheduler()->erase(&m_update_timeout);
  torrent::this_thread::scheduler()->erase(&m_stop_timeout);

  if (torrent::runtime::network_manager()->is_dht_active()) {
    LT_LOG("stopping server", 0);

    log_statistics(true);
    torrent::runtime::network_manager()->dht_controller()->stop();
  }
}

void
DhtManager::save_dht_cache() {
  if (!session_thread::manager()->is_used())
    return;

  if (!torrent::runtime::network_manager()->is_dht_valid())
    return;

  auto filename     = session_thread::manager()->path() + "rtorrent.dht_cache";
  auto filename_tmp = filename + ".new";
  auto cache_file   = std::fstream(filename_tmp.c_str(), std::ios::out | std::ios::trunc);

  if (!cache_file.is_open())
    return;

  auto file_mode = session_thread::manager()->file_mode();
  if (file_mode != 0 && ::chmod(filename_tmp.c_str(), file_mode) == -1) {
    LT_LOG_ERROR("could not set cache file permissions (path:%s)", filename_tmp.c_str());
    return;
  }

  torrent::Object cache = torrent::Object::create_map();
  cache_file << *torrent::runtime::network_manager()->dht_controller()->store_cache(&cache);

  // The data only reaches the kernel here, so this is where a full disk is seen.
  cache_file.close();

  if (!cache_file.good())
    return;

  ::rename(filename_tmp.c_str(), filename.c_str());
}

void
DhtManager::set_mode_by_user(const std::string& arg) {
  unsigned int mode = [arg]() {
      for (int i = 0; i < dht_settings_num; i++) {
        if (arg == dht_settings[i])
          return i;
      }

      throw torrent::input_error("Invalid dht mode: " + arg);
    }();

  m_set_by_user = true;

  if (!torrent::runtime::is_network_initialized()) {
    m_start = mode;
    return;
  }

  set_mode_directly(mode);
}

void
DhtManager::set_mode_directly(unsigned int mode) {
  if (mode >= dht_settings_num)
    throw torrent::input_error("Invalid dht mode.");

  m_start = mode;

  if (m_start == dht_off)
    stop_dht();
  else if (m_start == dht_on)
    start_dht();
}

void
DhtManager::set_auto_if_untouched_and_has_session() {
  if (m_set_by_user) {
    set_mode_directly(m_start);
    return;
  }

  if (rpc::call_command_string("session.path").empty()) {
    LT_LOG("DHT auto-start disabled, session path not set.", 0);
    return;
  }

  set_mode_directly(dht_auto);

  LT_LOG("DHT auto-start enabled.", 0);
}

void
DhtManager::update() {
  if (!torrent::runtime::network_manager()->is_dht_active())
    throw torrent::internal_error("DhtManager::update called with DHT inactive.");

  if (m_start == dht_auto && !m_stop_timeout.is_scheduled()) {
    DownloadList::const_iterator itr, end;

    for (itr = control->core()->download_list()->begin(), end = control->core()->download_list()->end(); itr != end; ++itr)
      if ((*itr)->download()->info()->is_active() && !(*itr)->download()->info()->is_private())
        break;

    if (itr == end) {
      m_stop_timeout.slot() = std::bind(&DhtManager::stop_dht, this);
      torrent::this_thread::scheduler()->wait_for_ceil_seconds(&m_stop_timeout, 15min);
    }
  }

  // While bootstrapping (log_statistics returns true), check every minute if it completed, otherwise update every 15 minutes.
  if (log_statistics(false))
    torrent::this_thread::scheduler()->wait_for_ceil_seconds(&m_update_timeout, 1min);
  else
    torrent::this_thread::scheduler()->wait_for_ceil_seconds(&m_update_timeout, 15min);
}

bool
DhtManager::log_statistics(bool force) {
  auto all_stats = torrent::runtime::network_manager()->dht_controller()->get_statistics();
  auto& stats = all_stats.v4.cycle == 0 && all_stats.v6.cycle != 0 ? all_stats.v6 : all_stats.v4;

  // Check for firewall problems.

  if (stats.cycle > 2 && stats.queries_sent - m_dhtPrevQueriesSent > 100 && stats.queries_received == m_dhtPrevQueriesReceived) {
    // We should have had clients ping us at least but have received
    // nothing, that means the UDP port is probably unreachable.
    if (torrent::runtime::network_manager()->is_dht_active_and_receiving_requests())
      LT_LOG("listening port appears to be unreachable, no queries received", 0);

    torrent::runtime::network_manager()->dht_controller()->set_receive_requests(false);
  }

  if (stats.queries_sent - m_dhtPrevQueriesSent > stats.num_nodes * 2 + 20 && stats.replies_received == m_dhtPrevRepliesReceived) {
    // No replies to over 20 queries plus two per node we have. Probably firewalled.
    if (!m_warned)
      LT_LOG("listening port appears to be firewalled, no replies received", 0);

    m_warned = true;
    return false;
  }

  m_warned = false;

  if (stats.queries_received > m_dhtPrevQueriesReceived)
    torrent::runtime::network_manager()->dht_controller()->set_receive_requests(true);

  // Nothing to log while bootstrapping, but check again every minute.
  if (stats.cycle <= 1) {
    m_dhtPrevCycle = stats.cycle;
    return true;
  }

  // If bootstrap completed between now and the previous check, notify user.
  if (m_dhtPrevCycle == 1) {
    char buffer[128];
    snprintf(buffer, sizeof(buffer), "DHT bootstrap complete, have %d nodes in %d buckets.", stats.num_nodes, stats.num_buckets);
    control->core()->push_log_complete(buffer);
    m_dhtPrevCycle = stats.cycle;
    return false;
  };

  // Standard DHT statistics on first real cycle, and every 8th cycle
  // afterwards (i.e. every 2 hours), or when forced.
  if ((force && stats.cycle != m_dhtPrevCycle) || stats.cycle == 3 || stats.cycle > m_dhtPrevCycle + 7) {
    char buffer[256];
    snprintf(buffer, sizeof(buffer),
             "DHT statistics: %d queries in, %d queries out, %d queries retried, %d replies received, "
             "%d known nodes in %d buckets, %d peers (highest: %d) tracked in %d torrents.",
             stats.queries_received - m_dhtPrevQueriesReceived,
             stats.queries_sent - m_dhtPrevQueriesSent,
             stats.queries_retried - m_dhtPrevQueriesRetried,
             stats.replies_received - m_dhtPrevRepliesReceived,
             stats.num_nodes,
             stats.num_buckets,
             stats.num_peers,
             stats.max_peers,
             stats.num_trackers);

    control->core()->push_log_complete(buffer);

    m_dhtPrevCycle = stats.cycle;
    m_dhtPrevQueriesSent = stats.queries_sent;
    m_dhtPrevQueriesRetried = stats.queries_retried;
    m_dhtPrevRepliesReceived = stats.replies_received;
    m_dhtPrevQueriesReceived = stats.queries_received;
  }

 return false;
}

torrent::Object
DhtManager::dht_statistics() {
  torrent::Object dhtStats = torrent::Object::create_map();

  dhtStats.insert_key("dht",              dht_settings[m_start]);
  dhtStats.insert_key("active",           torrent::runtime::network_manager()->is_dht_active());
  dhtStats.insert_key("throttle",         "");

  if (torrent::runtime::network_manager()->is_dht_active()) {
    auto all_stats = torrent::runtime::network_manager()->dht_controller()->get_statistics();
    auto& stats = all_stats.v4.cycle == 0 && all_stats.v6.cycle != 0 ? all_stats.v6 : all_stats.v4;
    auto& stats6 = all_stats.v6;

    dhtStats.insert_key("cycle",            stats.cycle);
    dhtStats.insert_key("queries_received", stats.queries_received);
    dhtStats.insert_key("queries_sent",     stats.queries_sent);
    dhtStats.insert_key("queries_retried",  stats.queries_retried);
    dhtStats.insert_key("replies_received", stats.replies_received);
    dhtStats.insert_key("errors_received",  stats.errors_received);
    dhtStats.insert_key("errors_caught",    stats.errors_caught);
    dhtStats.insert_key("bytes_read",       int64_t());
    dhtStats.insert_key("bytes_written",    int64_t());
    dhtStats.insert_key("nodes",            stats.num_nodes);
    dhtStats.insert_key("buckets",          stats.num_buckets);
    dhtStats.insert_key("peers",            stats.num_peers);
    dhtStats.insert_key("peers_max",        stats.max_peers);
    dhtStats.insert_key("torrents",         stats.num_trackers);

    // The IPv6 DHT (BEP 32, libtorrent-dht-ipv6.patch): its own table beside the IPv4 one.
    dhtStats.insert_key("active6",           stats6.cycle != 0);
    dhtStats.insert_key("cycle6",            stats6.cycle);
    dhtStats.insert_key("queries_received6", stats6.queries_received);
    dhtStats.insert_key("queries_sent6",     stats6.queries_sent);
    dhtStats.insert_key("queries_retried6",  stats6.queries_retried);
    dhtStats.insert_key("replies_received6", stats6.replies_received);
    dhtStats.insert_key("nodes6",            stats6.num_nodes);
    dhtStats.insert_key("buckets6",          stats6.num_buckets);
    dhtStats.insert_key("peers6",            stats6.num_peers);
    dhtStats.insert_key("torrents6",         stats6.num_trackers);
  }

  return dhtStats;
}

}
