#include "config.h"

#include "test/core/test_magnet_merge.h"

#include <cstdint>
#include <cstdlib>
#include <dirent.h>
#include <fstream>
#include <memory>
#include <string>
#include <unistd.h>
#include <torrent/data/file.h>
#include <torrent/exceptions.h>
#include <torrent/object_stream.h>
#include <torrent/runtime/download_manager.h>
#include <torrent/system/thread.h>
#include <torrent/torrent.h>
#include <torrent/tracker/tracker.h>
#include <torrent/utils/resume.h>
#include <torrent/utils/string_manip.h>

#include "control.h"
#include "core/download.h"
#include "core/download_factory.h"
#include "core/download_list.h"
#include "core/manager.h"
#include "core/view_manager.h"
#include "globals.h"
#include "rpc/parse_commands.h"
#include "session/download_storer.h"
#include "session/thread_session.h"
#include "test/helpers/mock_function.h"
#include "utils/directory.h"

CPPUNIT_TEST_SUITE_REGISTRATION(TestMagnetMerge);

void initialize_command_download();
void initialize_command_events();
void initialize_command_local();
void initialize_command_system();
void initialize_command_throttle();
void initialize_command_tracker();
void initialize_command_ui();

namespace {

// The rtorrent and resume sections a download created by the factory carries.
void
insert_rtorrent_defaults(torrent::Object* object) {
  object->insert_key("libtorrent_resume", torrent::Object::create_map());

  auto& rtorrent = object->insert_key("rtorrent", torrent::Object::create_map());
  rtorrent.insert_key("state", int64_t{0});
  rtorrent.insert_key("hashing", int64_t{0});
  rtorrent.insert_key("complete", int64_t{0});
}

core::Download*
insert_download(const char* announce = nullptr) {
  torrent::Object info = torrent::Object::create_map();
  info.insert_key("name", "test_magnet_merge");
  info.insert_key("length", int64_t{16});
  info.insert_key("piece length", int64_t{262144});
  info.insert_key("pieces", std::string(20, char(0)));

  auto* object = new torrent::Object(torrent::Object::create_map());
  object->insert_key("info", info);
  insert_rtorrent_defaults(object);

  if (announce != nullptr)
    object->insert_key("announce", announce);

  auto* download = new core::Download(torrent::runtime::download_manager()->add_new(std::unique_ptr<torrent::Object>(object), 1));
  control->core()->download_list()->insert(download);

  return download;
}

core::Download*
insert_meta_download(const std::string& magnet) {
  auto* object = new torrent::Object(torrent::Object::create_map());
  object->insert_key("magnet-uri", magnet);
  insert_rtorrent_defaults(object);

  auto& meta = object->insert_key("rtorrent_meta_download", torrent::Object::create_map());
  meta.insert_key("start", int64_t{0});
  meta.insert_key("print_log", int64_t{0});
  meta.insert_key("commands", torrent::Object::create_list());

  auto* download = new core::Download(torrent::runtime::download_manager()->add_new(std::unique_ptr<torrent::Object>(object), 1));
  control->core()->download_list()->insert(download);

  return download;
}

// Runs the callbacks the main thread has queued, the way its event loop does.
void
process_main_thread() {
  struct ThreadAccess : torrent::system::Thread {
    using torrent::system::Thread::process_events_without_cached_time;
  };

  auto process = &ThreadAccess::process_events_without_cached_time;

  for (int i = 0; i < 8; ++i)
    (torrent::main_thread::thread()->*process)();
}

std::string
make_temp_directory() {
  char temp_dir[] = "/tmp/rtorrent_test_magnet_merge_XXXXXX";

  CPPUNIT_ASSERT(mkdtemp(temp_dir) != nullptr);

  return std::string(temp_dir) + '/';
}

void
remove_temp_directory(const std::string& path) {
  DIR* dir = ::opendir(path.c_str());

  if (dir != nullptr) {
    while (struct dirent* entry = ::readdir(dir))
      if (entry->d_name[0] != '.')
        ::unlink((path + entry->d_name).c_str());

    ::closedir(dir);
  }

  ::rmdir(path.c_str());
}

// What load_session_torrents() in setup.cc does for each file in the session
// directory.
void
load_session_torrents_from(const std::string& path) {
  auto entries = session::DownloadStorer::get_formated_entries(path);

  for (const auto& entry : entries) {
    if (!entry.is_file())
      continue;

    auto* f = new core::DownloadFactory(control->core());

    f->set_session(true);
    f->set_init_load(true);
    f->slot_finished([f] { delete f; });
    f->load(entries.path() + entry.s_name);
    f->commit();
  }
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

size_t
tracker_count(core::Download* download, const std::string& url) {
  size_t count{};

  download->tracker_controller().c_for_each([&](const auto& tracker) {
      if (tracker.url() == url)
        ++count;
    });

  return count;
}

torrent::Object
merge_trackers(const std::string& uri) {
  return rpc::call_command("load.merge_trackers", torrent::Object(uri));
}

// Returns the input_error message if the merge failed, or an empty string.
std::string
merge_error(const std::string& uri) {
  try {
    merge_trackers(uri);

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

  if (!rpc::commands.has("d.tracker.insert"))
    initialize_command_download();

  if (!rpc::commands.has("load.merge_trackers"))
    initialize_command_events();

  if (!rpc::commands.has("directory.default"))
    initialize_command_local();

  // The metadata download transition goes through the ordinary creation path.
  if (!rpc::commands.has("view.add"))
    initialize_command_ui();

  if (!rpc::commands.has("throttle.min_uploads"))
    initialize_command_throttle();

  if (!rpc::commands.has("system.file.allocate"))
    initialize_command_system();

  if (!rpc::commands.has("trackers.numwant"))
    initialize_command_tracker();

  for (auto name : {"active", "stopped"})
    if (control->view_manager()->find(name) == control->view_manager()->end())
      control->view_manager()->insert(name);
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
  auto*    download = insert_download("https://existing.example/announce");
  uint32_t before   = download->tracker_list_size();

  CPPUNIT_ASSERT_EQUAL(int64_t{2}, merge_trackers(
    magnet_for(download,
               "&tr=https%3A%2F%2Fexisting.example%2Fannounce"
               "&tr=udp%3A%2F%2Ftracker.example%3A6969%2Fannounce"
               "&tr=https%3A%2F%2Ftracker.example%2Fannounce")).as_value());

  CPPUNIT_ASSERT_EQUAL(before + 2, download->tracker_list_size());
  CPPUNIT_ASSERT(has_tracker(download, "https://existing.example/announce"));
  CPPUNIT_ASSERT(has_tracker(download, "udp://tracker.example:6969/announce"));
  CPPUNIT_ASSERT(has_tracker(download, "https://tracker.example/announce"));
  CPPUNIT_ASSERT_EQUAL(size_t{1}, tracker_count(download, "https://existing.example/announce"));
}

void
TestMagnetMerge::test_is_idempotent() {
  auto*       download = insert_download();
  std::string magnet   = magnet_for(download,
                                    "&tr=https%3A%2F%2Ftracker.example%2Fannounce"
                                    "&tr=https%3A%2F%2Ftracker.example%2Fannounce");

  CPPUNIT_ASSERT_EQUAL(int64_t{1}, merge_trackers(magnet).as_value());

  uint32_t after_first = download->tracker_list_size();

  CPPUNIT_ASSERT_EQUAL(int64_t{0}, merge_trackers(magnet).as_value());
  CPPUNIT_ASSERT_EQUAL(after_first, download->tracker_list_size());
  CPPUNIT_ASSERT_EQUAL(size_t{1}, tracker_count(download, "https://tracker.example/announce"));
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
TestMagnetMerge::test_skips_unsupported_tracker_protocols() {
  auto*    download = insert_download();
  uint32_t before   = download->tracker_list_size();

  CPPUNIT_ASSERT_EQUAL(int64_t{1}, merge_trackers(
    magnet_for(download,
               "&tr=wss%3A%2F%2Ftracker.example%2Fannounce"
               "&tr=udp%3A%2F%2Ftracker.example%3A80")).as_value());

  CPPUNIT_ASSERT_EQUAL(before + 1, download->tracker_list_size());
  CPPUNIT_ASSERT(!has_tracker(download, "wss://tracker.example/announce"));
  CPPUNIT_ASSERT(has_tracker(download, "udp://tracker.example:80"));
}

void
TestMagnetMerge::test_load_merge_trackers_command() {
  auto* download = insert_download();

  CPPUNIT_ASSERT_EQUAL(int64_t{1}, merge_trackers(
    magnet_for(download, "&tr=udp%3A%2F%2Ftracker.example%3A80")).as_value());

  CPPUNIT_ASSERT(has_tracker(download, "udp://tracker.example:80"));
}

void
TestMagnetMerge::test_tracker_insert_if_missing() {
  auto*       download = insert_download("https://existing.example/announce");
  std::string url      = "udp://tracker.example:80";

  auto insert = [download](const std::string& insert_url) {
    return rpc::commands.call_command_d("d.tracker.insert_if_missing", download,
                                        rpc::create_object_list(int64_t{0}, insert_url)).as_value();
  };

  CPPUNIT_ASSERT_EQUAL(int64_t{0}, insert("https://existing.example/announce"));
  CPPUNIT_ASSERT_EQUAL(int64_t{1}, insert(url));
  CPPUNIT_ASSERT_EQUAL(int64_t{0}, insert(url));
  CPPUNIT_ASSERT_EQUAL(size_t{1}, tracker_count(download, url));
  CPPUNIT_ASSERT_EQUAL(size_t{1}, tracker_count(download, "https://existing.example/announce"));

  bool caught{};

  try {
    insert("wss://tracker.example/announce");

  } catch (const torrent::input_error& e) {
    caught = true;
    CPPUNIT_ASSERT(std::string(e.what()).find("matching tracker protocol") != std::string::npos);
  }

  CPPUNIT_ASSERT(caught);
  CPPUNIT_ASSERT_EQUAL(uint32_t{2}, download->tracker_list_size());
}

void
TestMagnetMerge::test_persists_tracker_settings() {
  auto*       download = insert_download();
  std::string url      = "https://tracker.example/announce";

  CPPUNIT_ASSERT_EQUAL(int64_t{1}, merge_trackers(
    magnet_for(download, "&tr=https%3A%2F%2Ftracker.example%2Fannounce")).as_value());

  // Write the session files the way a shutdown does, then start over from
  // them the way the next rtorrent process does.
  std::string session_dir = make_temp_directory();

  session::DownloadStorer storer(download);
  storer.build_full_streams();

  auto torrent_stream  = storer.torrent_stream();
  auto rtorrent_stream = storer.rtorrent_stream();
  auto resume_stream   = storer.libtorrent_stream();

  CPPUNIT_ASSERT_EQUAL(0, session::DownloadStorer::save_and_move_streams(
    storer.build_path(session_dir), false, 0600, torrent_stream.get(), rtorrent_stream.get(), resume_stream.get()));

  control->core()->download_list()->clear();

  load_session_torrents_from(session_dir);
  process_main_thread();

  CPPUNIT_ASSERT_EQUAL(size_t{1}, control->core()->download_list()->size());

  auto* restored = control->core()->download_list()->begin()->get();

  CPPUNIT_ASSERT_EQUAL(size_t{1}, tracker_count(restored, url));
  CPPUNIT_ASSERT_EQUAL(uint32_t{1}, restored->tracker_list_size());

  remove_temp_directory(session_dir);
}

void
TestMagnetMerge::test_meta_download() {
  std::string magnet = "magnet:?xt=urn:btih:1111111111111111111111111111111111111111"
                       "&tr=https%3A%2F%2Ftracker.example%2Fannounce";
  auto*       download = insert_meta_download(magnet);

  CPPUNIT_ASSERT(download->info()->is_meta_download());
  CPPUNIT_ASSERT(has_tracker(download, "https://tracker.example/announce"));

  CPPUNIT_ASSERT_EQUAL(int64_t{1}, merge_trackers(
    magnet + "&tr=udp%3A%2F%2Ftracker.example%3A80").as_value());

  CPPUNIT_ASSERT(has_tracker(download, "https://tracker.example/announce"));
  CPPUNIT_ASSERT(has_tracker(download, "udp://tracker.example:80"));
}

void
TestMagnetMerge::test_meta_download_transition() {
  std::string magnet = "magnet:?xt=urn:btih:2222222222222222222222222222222222222222"
                       "&tr=https%3A%2F%2Ftracker.example%2Fannounce";

  std::string base_dir = make_temp_directory();
  auto*       download = insert_meta_download(magnet);
  download->set_initial_base_directory(base_dir);

  CPPUNIT_ASSERT_EQUAL(int64_t{1}, merge_trackers(
    magnet + "&tr=udp%3A%2F%2Ftracker.example%3A80").as_value());

  // The metadata download writes the info dictionary it received to its file.
  download->download()->open();

  std::string metafile = (*download->file_list()->begin())->frozen_path().str();

  torrent::Object info = torrent::Object::create_map();
  info.insert_key("name", "test_magnet_merge_meta");
  info.insert_key("length", int64_t{16});
  info.insert_key("piece length", int64_t{262144});
  info.insert_key("pieces", std::string(20, char(1)));

  {
    std::ofstream file(metafile.c_str(), std::ios::out | std::ios::binary | std::ios::trunc);
    torrent::object_write_bencode(&file, &info);
    CPPUNIT_ASSERT(file.good());
  }

  rpc::call_command("pieces.hash.on_completion.set", int64_t{0});
  download->data()->slot_download_done()();

  process_main_thread();

  CPPUNIT_ASSERT_EQUAL(size_t{1}, control->core()->download_list()->size());

  auto* restored = control->core()->download_list()->begin()->get();

  CPPUNIT_ASSERT(!restored->info()->is_meta_download());
  CPPUNIT_ASSERT_EQUAL(size_t{1}, tracker_count(restored, "https://tracker.example/announce"));
  CPPUNIT_ASSERT_EQUAL(size_t{1}, tracker_count(restored, "udp://tracker.example:80"));
  CPPUNIT_ASSERT_EQUAL(uint32_t{2}, restored->tracker_list_size());

  rpc::call_command("pieces.hash.on_completion.set", int64_t{1});

  remove_temp_directory(base_dir);
}
