#include "config.h"

#include "test/core/test_magnet_merge.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <torrent/exceptions.h>
#include <torrent/runtime/download_manager.h>
#include <torrent/torrent.h>
#include <torrent/tracker/tracker.h>
#include <torrent/utils/string_manip.h>

#include "control.h"
#include "core/download.h"
#include "core/download_list.h"
#include "core/manager.h"
#include "core/view_manager.h"
#include "globals.h"
#include "rpc/parse_commands.h"
#include "session/thread_session.h"
#include "test/helpers/mock_function.h"

CPPUNIT_TEST_SUITE_REGISTRATION(TestMagnetMerge);

void initialize_command_events();

namespace {

core::Download*
insert_download() {
  torrent::Object info = torrent::Object::create_map();
  info.insert_key("name", "test_magnet_merge");
  info.insert_key("length", int64_t{16});
  info.insert_key("piece length", int64_t{262144});
  info.insert_key("pieces", std::string(20, char(0)));

  auto* object = new torrent::Object(torrent::Object::create_map());
  object->insert_key("info", info);
  object->insert_key("rtorrent", torrent::Object::create_map());

  auto* download = new core::Download(torrent::runtime::download_manager()->add_new(std::unique_ptr<torrent::Object>(object), 1));
  control->core()->download_list()->insert(download);

  return download;
}

std::string
magnet_for(core::Download* download, const std::string& trackers) {
  return "magnet:?xt=urn:btih:" +
         torrent::utils::transform_to_hex_str(download->info()->hash()) + trackers;
}

bool
has_tracker(core::Download* download, const std::string& url) {
  return download->tracker_controller().c_find_if([&url](const torrent::tracker::Tracker& tracker) {
      return tracker.url() == url;
    }).is_valid();
}

// Returns the input_error message if the merge failed, or an empty string.
std::string
merge_error(const std::string& uri) {
  try {
    control->core()->merge_magnet_trackers(uri);

  } catch (const torrent::input_error& e) {
    return e.what();
  }

  return {};
}

} // namespace

void
TestMagnetMerge::setUp() {
  test_fixture::setUp();
  mock_redirect_defaults();

  torrent::initialize_main_thread();
  torrent::initialize();
  session::ThreadSession::create_thread();

  if (control == nullptr)
    control = new Control;

  if (!rpc::commands.has("load.merge_trackers"))
    initialize_command_events();
}

void
TestMagnetMerge::tearDown() {
  control->core()->download_list()->clear();
  control->view_manager()->clear();

  session::ThreadSession::destroy_thread();
  torrent::cleanup();

  test_fixture::tearDown();
}

void
TestMagnetMerge::test_adds_missing_trackers() {
  auto*    download = insert_download();
  uint32_t before   = download->tracker_list_size();

  CPPUNIT_ASSERT_EQUAL(uint32_t(2), control->core()->merge_magnet_trackers(
    magnet_for(download,
               "&tr=udp%3A%2F%2Ftracker.example%3A6969%2Fannounce"
               "&tr=https%3A%2F%2Ftracker.example%2Fannounce")));

  CPPUNIT_ASSERT_EQUAL(before + 2, download->tracker_list_size());
  CPPUNIT_ASSERT(has_tracker(download, "udp://tracker.example:6969/announce"));
  CPPUNIT_ASSERT(has_tracker(download, "https://tracker.example/announce"));

  // The merged trackers must reach the session torrent, and the torrent a
  // finished metadata download is rebuilt from, through announce-list.
  auto& announce_list = download->bencode()->get_key_list("announce-list");
  bool  in_bencode{};

  for (const auto& group : announce_list) {
    for (const auto& tracker : group.as_list())
      in_bencode |= tracker.as_string() == "udp://tracker.example:6969/announce";
  }

  CPPUNIT_ASSERT(in_bencode);
}

void
TestMagnetMerge::test_is_idempotent() {
  auto*       download = insert_download();
  std::string magnet   = magnet_for(download, "&tr=https%3A%2F%2Ftracker.example%2Fannounce");

  CPPUNIT_ASSERT_EQUAL(uint32_t(1), control->core()->merge_magnet_trackers(magnet));

  uint32_t after_first = download->tracker_list_size();

  CPPUNIT_ASSERT_EQUAL(uint32_t(0), control->core()->merge_magnet_trackers(magnet));
  CPPUNIT_ASSERT_EQUAL(after_first, download->tracker_list_size());

  auto& groups = download->bencode()->get_key_list("announce-list");

  CPPUNIT_ASSERT_EQUAL(size_t(1), groups.size());
}

void
TestMagnetMerge::test_rejects_unknown_hash_and_invalid_uri() {
  insert_download();

  CPPUNIT_ASSERT_EQUAL(std::string("Magnet URI info hash is not loaded."),
                       merge_error("magnet:?xt=urn:btih:0123456789abcdef0123456789abcdef01234567"
                                   "&tr=https%3A%2F%2Ftracker.example%2Fannounce"));

  CPPUNIT_ASSERT_EQUAL(std::string("Invalid magnet URI."), merge_error("magnet:?dn=no-hash"));
}

void
TestMagnetMerge::test_load_merge_trackers_command() {
  auto* download = insert_download();

  torrent::Object magnet(magnet_for(download, "&tr=udp%3A%2F%2Ftracker.example%3A80"));

  CPPUNIT_ASSERT_EQUAL(int64_t{1}, rpc::call_command("load.merge_trackers", magnet).as_value());

  CPPUNIT_ASSERT(has_tracker(download, "udp://tracker.example:80"));
}

void
TestMagnetMerge::test_duplicate_magnet_error() {
  auto*       download = insert_download();
  std::string magnet   = magnet_for(download, "&tr=udp%3A%2F%2Ftracker.example%3A80");

  bool caught{};

  try {
    control->core()->try_create_download(magnet, core::Manager::create_quiet, core::Manager::command_list_type());

  } catch (const core::duplicate_magnet_error& e) {
    caught = true;
    CPPUNIT_ASSERT_EQUAL(std::string("Info hash already used by another torrent."), std::string(e.what()));

  } catch (const torrent::input_error& e) {
    CPPUNIT_FAIL("Unexpected error: " + std::string(e.what()));
  }

  CPPUNIT_ASSERT(caught);
}
