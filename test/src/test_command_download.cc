#include "config.h"

#include "test/src/test_command_download.h"

#include <cstdlib>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>
#include <torrent/data/file_list.h>
#include <torrent/download/download.h>
#include <torrent/exceptions.h>
#include <torrent/object.h>
#include <torrent/object_stream.h>
#include <torrent/utils/resume.h>
#include <torrent/runtime/download_manager.h>
#include <torrent/runtime/network_manager.h>
#include <torrent/torrent.h>
#include <torrent/tracker/dht_controller.h>
#include <torrent/tracker/tracker.h>
#include <torrent/utils/functional.h>
#include <torrent/utils/string_manip.h>

#include "control.h"
#include "core/download.h"
#include "core/manager.h"
#include "globals.h"
#include "rpc/parse_commands.h"
#include "session/download_storer.h"
#include "session/session_manager.h"
#include "session/thread_session.h"

CPPUNIT_TEST_SUITE_REGISTRATION(TestCommandDownload);

void initialize_command_download();
void initialize_command_local();
torrent::string_utf8 retrieve_d_base_path(const torrent::FileList* file_list, const std::string& name);
torrent::string_utf8 retrieve_d_base_filename(const torrent::FileList* file_list, const std::string& name);

class TrackerTest {
public:
  static void receive_success(core::Download* download, const torrent::tracker::Tracker& tracker);
  static void receive_failure(core::Download* download, const torrent::tracker::Tracker& tracker);
};

void
TrackerTest::receive_success(core::Download* download, const torrent::tracker::Tracker& tracker) {
  tracker.lock_and_call_state([](const auto& state) {
      const_cast<torrent::tracker::TrackerState&>(state).add_success_request(1s);
    });
  torrent::utils::slot_list_call(download->info()->signal_tracker_success());
}

void
TrackerTest::receive_failure(core::Download* download, const torrent::tracker::Tracker& tracker) {
  tracker.lock_and_call_state([](const auto& state) {
      const_cast<torrent::tracker::TrackerState&>(state).add_failed_request(1s);
    });
  torrent::utils::slot_list_call(download->info()->signal_tracker_failed(), std::string("offline"));
}

namespace {

// Valid UTF-8 with a carriage return and a C0 control character.
const std::string control_name = "cr\r ctl\x01 \xc3\xa9.bin";

core::Download*
insert_download(core::DownloadList* list, const std::string& name, const char* announce = nullptr) {
  torrent::Object info = torrent::Object::create_map();
  info.insert_key("name", name);
  info.insert_key("length", int64_t{16});
  info.insert_key("piece length", int64_t{262144});
  info.insert_key("pieces", std::string(20, char(0)));

  auto* object = new torrent::Object(torrent::Object::create_map());
  object->insert_key("info", info);
  object->insert_key("rtorrent", torrent::Object::create_map());
  object->insert_key("libtorrent_resume", torrent::Object::create_map());

  if (announce != nullptr)
    object->insert_key("announce", announce);

  auto* download = new core::Download(torrent::runtime::download_manager()->add_new(std::unique_ptr<torrent::Object>(object), 0));
  list->insert(download);

  return download;
}

torrent::Object
call_d(const char* key, core::Download* download) {
  return rpc::commands.call_command_d(key, download, torrent::Object());
}

}

void
TestCommandDownload::setUp() {
  // DownloadManager::add_new() opens a socket through the mocked fd functions.
  mock_redirect_defaults();

  torrent::initialize_main_thread();
  torrent::initialize();

  if (control == nullptr)
    control = new Control;

  if (!rpc::commands.has("d.name"))
    initialize_command_download();
}

void
TestCommandDownload::tearDown() {
  m_list.clear();

  torrent::cleanup();
}

void
TestCommandDownload::test_name_or_base64() {
  auto* plain    = insert_download(&m_list, "plain.bin");
  auto* download = insert_download(&m_list, control_name);

  auto plain_result = call_d("d.name.or_base64", plain);
  CPPUNIT_ASSERT_EQUAL(std::string("plain.bin"), plain_result.as_string());
  CPPUNIT_ASSERT_EQUAL(uint32_t{0}, plain_result.flags());

  auto result = call_d("d.name.or_base64", download);
  CPPUNIT_ASSERT_EQUAL(torrent::utils::transform_to_base64(control_name), result.as_string());
  CPPUNIT_ASSERT_EQUAL(torrent::Object::flag_base64 | torrent::Object::flag_as_binary, result.flags());

  CPPUNIT_ASSERT_EQUAL(control_name, call_d("d.name", download).as_string());
  CPPUNIT_ASSERT_EQUAL(uint32_t{0}, call_d("d.name", download).flags());
}

void
TestCommandDownload::test_name_or_as_binary() {
  auto* plain    = insert_download(&m_list, "plain.bin");
  auto* download = insert_download(&m_list, control_name);

  auto plain_result = call_d("d.name.or_as_binary", plain);
  CPPUNIT_ASSERT_EQUAL(std::string("plain.bin"), plain_result.as_string());
  CPPUNIT_ASSERT_EQUAL(uint32_t{0}, plain_result.flags());

  auto result = call_d("d.name.or_as_binary", download);
  CPPUNIT_ASSERT_EQUAL(control_name, result.as_string());
  CPPUNIT_ASSERT_EQUAL(torrent::Object::flag_as_binary, result.flags());
}

void
TestCommandDownload::test_empty_file_list_base_path() {
  torrent::FileList files;
  files.set_root_dir("/tmp/downloads/");

  CPPUNIT_ASSERT_EQUAL(std::string("/tmp/downloads/safe-name"), retrieve_d_base_path(&files, "safe-name").str());
  CPPUNIT_ASSERT_EQUAL(std::string("safe-name"), retrieve_d_base_filename(&files, "safe-name").str());

  files.set_multi_file(true);
  CPPUNIT_ASSERT_EQUAL(std::string("/tmp/downloads/safe-name"), retrieve_d_base_path(&files, "safe-name").str());
  CPPUNIT_ASSERT_EQUAL(std::string("safe-name"), retrieve_d_base_filename(&files, "safe-name").str());
  CPPUNIT_ASSERT_THROW(retrieve_d_base_path(&files, ""), torrent::input_error);
  CPPUNIT_ASSERT_THROW(retrieve_d_base_filename(&files, ""), torrent::input_error);

  files.set_root_dir("");
  CPPUNIT_ASSERT_EQUAL(std::string("./safe-name"), retrieve_d_base_path(&files, "safe-name").str());
}

void
TestCommandDownload::test_directory_validation() {
  if (!rpc::commands.has("directory.default"))
    initialize_command_local();

  const auto old_default = rpc::call_command_string("directory.default");
  const auto old_magnet  = control->core()->magnet_path();

  char temp[] = "/tmp/rtorrent_directory_XXXXXX";
  CPPUNIT_ASSERT(mkdtemp(temp) != nullptr);
  const auto link = std::string(temp) + "/link";
  torrent::utils::scope_guard cleanup([&] {
    rpc::call_command("directory.default.set", old_default);
    control->core()->set_magnet_path(old_magnet);
    session::ThreadSession::destroy_thread();
    unlink(link.c_str());
    rmdir(temp);
  });

  const auto root        = resolve_path_or_throw(temp);
  const auto default_dir = root + "/default/download";
  session::ThreadSession::create_thread();
  rpc::call_command("directory.default.set", default_dir);
  session_thread::manager()->set_path(root + "/session/data");
  control->core()->set_magnet_path(root + "/magnet/data");
  CPPUNIT_ASSERT_EQUAL(0, symlink("/etc", link.c_str()));

  auto* download = insert_download(&m_list, "download");
  download->set_directory(default_dir);
  CPPUNIT_ASSERT_EQUAL(default_dir, download->file_list()->root_dir());

  std::vector<std::string> invalid_paths{
    "", "/", "/etc", "/etc/ssh", root, root + "/default",
    root + "/session", root + "/session/data", root + "/magnet", root + "/magnet/data",
    root + "/link/missing", root + "/other/../session", std::string("x\0y", 3)};

  const char* home = std::getenv("HOME");
  if (home != nullptr && *home != '\0') {
    invalid_paths.emplace_back(home);
    rpc::call_command("directory.default.set", home);
    CPPUNIT_ASSERT_THROW(download->set_directory(home), torrent::input_error);
    rpc::call_command("directory.default.set", default_dir);
    download->set_directory(std::string(home) + "/rtorrent-unusual-download");
  }

  for (const auto& invalid : invalid_paths)
    CPPUNIT_ASSERT_THROW(download->set_directory(invalid), torrent::input_error);

  download->set_directory(default_dir + "/child");
  download->set_directory(root + "/default-sibling");
  download->set_base_directory(default_dir + "/");
  CPPUNIT_ASSERT_EQUAL(default_dir, download->file_list()->root_dir());

  download->file_list()->set_multi_file(true);
  download->set_directory(default_dir);
  CPPUNIT_ASSERT_EQUAL(default_dir + "/download", download->file_list()->root_dir());
  CPPUNIT_ASSERT_THROW(download->set_directory(""), torrent::input_error);
  CPPUNIT_ASSERT_THROW(download->set_directory(root + "/default/"), torrent::input_error);

  download->download()->open();
  CPPUNIT_ASSERT_THROW(download->set_base_directory(default_dir), torrent::input_error);
  CPPUNIT_ASSERT(download->is_open());
  download->download()->close();

  for (const auto& invalid : invalid_paths)
    CPPUNIT_ASSERT_THROW(download->set_base_directory(invalid), torrent::input_error);

  CPPUNIT_ASSERT_EQUAL(default_dir + "/download", download->file_list()->root_dir());
  CPPUNIT_ASSERT_EQUAL(default_dir + "/download", download->bencode()->get_key("rtorrent").get_key_string("directory"));

  download->set_initial_directory(root + "/other/");
  CPPUNIT_ASSERT_EQUAL(root + "/other/download", download->file_list()->root_dir());
  download->set_initial_directory("");
  CPPUNIT_ASSERT_EQUAL(std::string("download"), download->file_list()->root_dir());
  download->file_list()->set_multi_file(false);
}

void
TestCommandDownload::test_tracker_message_follows_enabled_tracker_results() {
  auto* download = insert_download(&m_list, "tracker-message.bin");
  auto trackers = download->tracker_controller();
  trackers.add_extra_tracker(1, "http://127.0.0.1/first/announce");
  trackers.add_extra_tracker(2, "http://127.0.0.1/second/announce");
  trackers.add_extra_tracker(3, "http://127.0.0.1/third/announce");

  const auto first = trackers.find_if([](const auto& tracker) { return tracker.group() == 1; });
  auto second = trackers.find_if([](const auto& tracker) { return tracker.group() == 2; });
  CPPUNIT_ASSERT(first.is_valid());
  CPPUNIT_ASSERT(second.is_valid());

  TrackerTest::receive_failure(download, first);
  CPPUNIT_ASSERT_EQUAL(std::string("Tracker: [offline]"), call_d("d.message", download).as_string());

  TrackerTest::receive_success(download, second);
  CPPUNIT_ASSERT_EQUAL(std::string(), call_d("d.message", download).as_string());

  download->set_message("Existing status");
  TrackerTest::receive_failure(download, first);
  CPPUNIT_ASSERT_EQUAL(std::string("Existing status"), call_d("d.message", download).as_string());

  second.disable();
  TrackerTest::receive_failure(download, first);
  CPPUNIT_ASSERT_EQUAL(std::string("Tracker: [offline]"), call_d("d.message", download).as_string());

  TrackerTest::receive_success(download, second);
  CPPUNIT_ASSERT_EQUAL(std::string(), call_d("d.message", download).as_string());

  second.enable();
  TrackerTest::receive_success(download, second);
  CPPUNIT_ASSERT_EQUAL(std::string(), call_d("d.message", download).as_string());
  TrackerTest::receive_failure(download, second);
  CPPUNIT_ASSERT_EQUAL(std::string("Tracker: [offline]"), call_d("d.message", download).as_string());
}

void
TestCommandDownload::test_tracker_message_reports_failure_with_dht_success() {
  torrent::runtime::network_manager()->dht_controller()->initialize(torrent::Object::create_map());

  auto* download = insert_download(&m_list, "tracker-message-dht.bin", "http://127.0.0.1/only/announce");
  auto trackers = download->tracker_controller();

  const auto http = trackers.find_if([](const auto& tracker) { return tracker.type() == torrent::TRACKER_HTTP; });
  const auto dht  = trackers.find_if([](const auto& tracker) { return tracker.type() == torrent::TRACKER_DHT; });
  CPPUNIT_ASSERT_EQUAL(uint32_t{2}, trackers.size());
  CPPUNIT_ASSERT(http.is_valid());
  CPPUNIT_ASSERT(dht.is_valid());

  TrackerTest::receive_success(download, dht);
  CPPUNIT_ASSERT(dht.state().is_in_use());

  TrackerTest::receive_failure(download, http);
  CPPUNIT_ASSERT_EQUAL(std::string("Tracker: [offline]"), call_d("d.message", download).as_string());
}

void
TestCommandDownload::test_activity_statistics() {
  auto* download = insert_download(&m_list, "activity.bin");

  for (auto* key : {"d.duration.downloading", "d.duration.seeding", "d.duration.active", "d.timestamp.last_active"})
    CPPUNIT_ASSERT_EQUAL(int64_t{0}, call_d(key, download).as_value());

  auto resume = torrent::Object::create_map();
  resume.insert_key("time_seeding", "invalid");
  torrent::resume_load_statistics(*download->download(), resume);

  CPPUNIT_ASSERT_EQUAL(int64_t{0}, call_d("d.duration.active", download).as_value());
  CPPUNIT_ASSERT_EQUAL(int64_t{0}, call_d("d.timestamp.last_active", download).as_value());

  resume.insert_key("time_downloading", 12);
  resume.insert_key("time_seeding", 34);
  resume.insert_key("last_active", int64_t{1700000000});
  torrent::resume_load_statistics(*download->download(), resume);

  session::DownloadStorer storer(download);
  storer.build_resume_streams();

  auto saved_stream = storer.libtorrent_stream();
  torrent::Object saved;
  *saved_stream >> saved;
  CPPUNIT_ASSERT(saved.is_map());

  auto* restored = insert_download(&m_list, "restored.bin");
  torrent::resume_load_statistics(*restored->download(), saved);

  CPPUNIT_ASSERT_EQUAL(int64_t{12}, call_d("d.duration.downloading", restored).as_value());
  CPPUNIT_ASSERT_EQUAL(int64_t{34}, call_d("d.duration.seeding", restored).as_value());
  CPPUNIT_ASSERT_EQUAL(int64_t{46}, call_d("d.duration.active", restored).as_value());
  CPPUNIT_ASSERT_EQUAL(int64_t{1700000000}, call_d("d.timestamp.last_active", restored).as_value());
}
