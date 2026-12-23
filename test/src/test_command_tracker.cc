#include "config.h"

#include "test/src/test_command_tracker.h"

#include <torrent/runtime/network_config.h>
#include <torrent/runtime/network_manager.h>
#include <torrent/runtime/socket_manager.h>
#include <torrent/torrent.h>
#include <torrent/tracker/dht_controller.h>

#include "control.h"
#include "core/dht_manager.h"
#include "core/manager.h"
#include "globals.h"
#include "command_helpers.h"
#include "rpc/parse_commands.h"

CPPUNIT_TEST_SUITE_REGISTRATION(TestCommandTracker);

void initialize_command_tracker();

static void
call_set(const char* value) {
  rpc::commands.call_command("dht.override_port.set", torrent::Object(std::string(value)));
}

static uint16_t
override_port() {
  return torrent::runtime::network_config()->override_dht_port();
}

void
TestCommandTracker::setUp() {
  torrent::initialize_main_thread();
  torrent::initialize();

  if (control == nullptr)
    control = new Control;

  if (!rpc::commands.has("dht.override_port.set"))
    initialize_command_tracker();
}

void
TestCommandTracker::tearDown() {
  torrent::cleanup();
}

void
TestCommandTracker::test_dht_override_port_in_range() {
  call_set("6881");
  CPPUNIT_ASSERT_EQUAL(uint16_t{6881}, override_port());

  call_set("65535");
  CPPUNIT_ASSERT_EQUAL(uint16_t{65535}, override_port());
}

void
TestCommandTracker::test_dht_override_port_out_of_range() {
  call_set("6881");

  CPPUNIT_ASSERT_THROW(call_set("70000"), torrent::input_error);
  CPPUNIT_ASSERT_EQUAL(uint16_t{6881}, override_port());

  CPPUNIT_ASSERT_THROW(call_set("-1"), torrent::input_error);
  CPPUNIT_ASSERT_EQUAL(uint16_t{6881}, override_port());
}

void
TestCommandTracker::test_checked_port_value() {
  CPPUNIT_ASSERT_EQUAL(uint16_t{0}, checked_port_value(0, "test"));
  CPPUNIT_ASSERT_EQUAL(uint16_t{6881}, checked_port_value(6881, "test"));
  CPPUNIT_ASSERT_EQUAL(uint16_t{65535}, checked_port_value(65535, "test"));

  CPPUNIT_ASSERT_THROW(checked_port_value(-1, "test"), torrent::input_error);
  CPPUNIT_ASSERT_THROW(checked_port_value(65536, "test"), torrent::input_error);
  CPPUNIT_ASSERT_THROW(checked_port_value(4294967296, "test"), torrent::input_error);
}

void
TestCommandTracker::test_dht_statistics_retries() {
  auto* dht = torrent::runtime::network_manager()->dht_controller();
  torrent::runtime::socket_manager()->set_max_size_and_adjust(1024);
  torrent::runtime::network_config()->set_override_dht_port(43851);
  dht->initialize(torrent::Object::create_map());
  CPPUNIT_ASSERT(dht->start());

  auto stats = rpc::commands.call_command("dht.statistics", torrent::Object());
  CPPUNIT_ASSERT(stats.has_key_value("queries_retried"));
  CPPUNIT_ASSERT(stats.has_key_value("queries_retried6"));
  CPPUNIT_ASSERT_EQUAL(int64_t{0}, stats.get_key_value("queries_retried"));
  CPPUNIT_ASSERT_EQUAL(int64_t{0}, stats.get_key_value("queries_retried6"));
  CPPUNIT_ASSERT_EQUAL(int64_t{0}, stats.get_key_value("replies_sent"));
  CPPUNIT_ASSERT_EQUAL(int64_t{0}, stats.get_key_value("replies_sent6"));
  CPPUNIT_ASSERT(stats.has_key_value("queries_sent"));
  CPPUNIT_ASSERT(stats.has_key_value("queries_sent6"));

  dht->stop();
}

void
TestCommandTracker::test_dht_statistics_logging_families() {
  core::DhtManager manager;
  torrent::tracker::DhtController::statistics_type stats;
  stats.v4.cycle = 1;
  stats.v6.cycle = 1;
  CPPUNIT_ASSERT(manager.log_statistics(false, stats));

  stats.v4.cycle = 2;
  CPPUNIT_ASSERT(manager.log_statistics(false, stats));
  stats.v4.cycle = 3;
  stats.v4.queries_sent = 10;
  stats.v4.queries_retried = 2;
  stats.v4.replies_sent = 7;
  CPPUNIT_ASSERT(manager.log_statistics(false, stats));

  stats.v6.cycle = 2;
  CPPUNIT_ASSERT(!manager.log_statistics(false, stats));
  stats.v6.cycle = 3;
  stats.v6.queries_sent = 15;
  stats.v6.queries_retried = 4;
  stats.v6.replies_sent = 9;
  CPPUNIT_ASSERT(!manager.log_statistics(false, stats));
  CPPUNIT_ASSERT(!manager.log_statistics(false, stats));

  stats.v4.cycle = 4;
  stats.v4.queries_sent = 13;
  stats.v4.queries_retried = 3;
  stats.v4.replies_sent = 12;
  CPPUNIT_ASSERT(!manager.log_statistics(true, stats));

  auto* log = control->core()->log_complete();
  auto guard = std::lock_guard(*log);
  bool found4{};
  bool found6{};
  bool found_delta{};
  unsigned int count6{};

  for (const auto& entry : *log) {
    found4 = found4 || entry.message.find("DHT IPv4 statistics: 0 queries in, 10 queries out, 2 queries retried, 7 replies sent") != std::string::npos;
    found_delta = found_delta || entry.message.find("DHT IPv4 statistics: 0 queries in, 3 queries out, 1 queries retried, 5 replies sent") != std::string::npos;

    if (entry.message.find("DHT IPv6 statistics: 0 queries in, 15 queries out, 4 queries retried, 9 replies sent") != std::string::npos) {
      found6 = true;
      ++count6;
    }
  }

  CPPUNIT_ASSERT(found4);
  CPPUNIT_ASSERT(found6);
  CPPUNIT_ASSERT(found_delta);
  CPPUNIT_ASSERT_EQUAL(1u, count6);
  CPPUNIT_ASSERT_EQUAL(13u, manager.m_log_v4.previous.queries_sent);
  CPPUNIT_ASSERT_EQUAL(15u, manager.m_log_v6.previous.queries_sent);
}

void
TestCommandTracker::test_dht_statistics_reachability_families() {
  core::DhtManager manager;
  torrent::tracker::DhtController::statistics_type stats;
  auto* dht = torrent::runtime::network_manager()->dht_controller();
  stats.v4.cycle = 3;
  stats.v6.cycle = 1;
  stats.v4.queries_sent = 101;
  CPPUNIT_ASSERT(manager.log_statistics(false, stats));
  CPPUNIT_ASSERT(manager.m_log_v4.unreachable);
  CPPUNIT_ASSERT(!manager.m_log_v6.unreachable);
  CPPUNIT_ASSERT(dht->is_receiving_requests());

  stats.v6.cycle = 3;
  stats.v6.queries_sent = 101;
  CPPUNIT_ASSERT(!manager.log_statistics(false, stats));
  CPPUNIT_ASSERT(manager.m_log_v6.unreachable);
  CPPUNIT_ASSERT(!dht->is_receiving_requests());

  stats.v4.queries_received = 1;
  CPPUNIT_ASSERT(!manager.log_statistics(false, stats));
  CPPUNIT_ASSERT(dht->is_receiving_requests());
  CPPUNIT_ASSERT(!manager.m_log_v4.unreachable);
  CPPUNIT_ASSERT(manager.m_log_v6.unreachable);

  stats.v4.cycle = 0;
  CPPUNIT_ASSERT(!manager.log_statistics(false, stats));
  CPPUNIT_ASSERT(!dht->is_receiving_requests());

  stats.v6.queries_received = 1;
  CPPUNIT_ASSERT(!manager.log_statistics(false, stats));
  CPPUNIT_ASSERT(dht->is_receiving_requests());
}
