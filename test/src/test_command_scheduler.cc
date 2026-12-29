#include "config.h"

#include "test/src/test_command_scheduler.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <initializer_list>
#include <memory>
#include <string>
#include <unistd.h>
#include <vector>
#include <torrent/data/download_data.h>
#include <torrent/data/file.h>
#include <torrent/data/file_list.h>
#include <torrent/exceptions.h>
#include <torrent/object.h>
#include <torrent/runtime/download_manager.h>
#include <torrent/system/scheduler.h>
#include <torrent/system/thread.h>
#include <torrent/torrent.h>
#include <torrent/utils/log.h>
#include <torrent/utils/log_buffer.h>

#include "command_helpers.h"
#include "control.h"
#include "core/download.h"
#include "core/download_list.h"
#include "core/manager.h"
#include "core/view.h"
#include "core/view_manager.h"
#include "globals.h"
#include "rpc/parse_commands.h"
#include "session/thread_session.h"

CPPUNIT_TEST_SUITE_REGISTRATION(TestSchedulerSimple);

void initialize_command_download();
void initialize_command_local();
void initialize_command_scheduler();
void initialize_command_system();
void initialize_command_throttle();
void initialize_command_ui();

namespace {

struct ThreadAccess : torrent::system::Thread {
  using torrent::system::Thread::process_events_without_cached_time;
  using torrent::system::Thread::set_cached_time;
};

const char* hook_command = "test.scheduler_simple.hook";
const char* log_name     = "test_scheduler_simple";

const std::string events[] = {
  "event.download.finished",
  "event.download.hash_done",
  "event.download.hash_failed",
  "event.download.hash_queued",
  "event.download.hash_removed",
  "event.download.partially_done",
  "event.download.partially_restarted",
  "event.download.paused",
  "event.download.resumed",
};

const char* changed_message = "Scheduler stopped: an event handler changed the started view.";
const char* shrink_message  = "Scheduler stopped: an event handler prevented the active view from shrinking.";
const char* excess_message  = "Scheduler stopped: an event handler prevented the scheduler_downloading view from shrinking.";

std::vector<core::Download*> downloads;

core::View* active;
core::View* downloading;
core::View* started;

void (*on_resumed)(core::Download*);
void (*on_hook)(core::Download*);

int created;

std::string nested_refusal;

std::chrono::minutes log_advance;

std::string temp_dir;

core::Download*
new_download() {
  torrent::Object info = torrent::Object::create_map();
  info.insert_key("name", "d" + std::to_string(created++));
  info.insert_key("length", int64_t{16});
  info.insert_key("piece length", int64_t{262144});
  info.insert_key("pieces", std::string(20, char(0)));

  torrent::Object rtorrent = torrent::Object::create_map();
  rtorrent.insert_key("complete", int64_t{0});
  rtorrent.insert_key("hashing", int64_t{0});
  rtorrent.insert_key("priority", int64_t{2});
  rtorrent.insert_key("state", int64_t{1});
  rtorrent.insert_key("state_changed", int64_t{0});
  rtorrent.insert_key("state_counter", int64_t{0});
  rtorrent.insert_key("connection_leech", std::string("leech"));
  rtorrent.insert_key("choke_heuristics.up.leech", std::string("upload_leech"));
  rtorrent.insert_key("choke_heuristics.down.leech", std::string("download_leech"));
  rtorrent.insert_key("connection_seed", std::string("seed"));
  rtorrent.insert_key("choke_heuristics.up.seed", std::string("upload_leech"));
  rtorrent.insert_key("choke_heuristics.down.seed", std::string("download_leech"));

  auto object = new torrent::Object(torrent::Object::create_map());
  object->insert_key("info", info);
  object->insert_key("rtorrent", rtorrent);
  object->insert_key("libtorrent_resume", torrent::Object::create_map());

  return new core::Download(torrent::runtime::download_manager()->add_new(std::unique_ptr<torrent::Object>(object), 0));
}

void
process_events() {
  auto process = &ThreadAccess::process_events_without_cached_time;
  (torrent::main_thread::thread()->*process)();
}

void
mark_hash_checked(core::Download* download, bool all_chunks = false) {
  download->download()->open();
  download->download()->set_bitfield(all_chunks);

  auto callback = download->data()->slot_initial_hash();
  download->data()->slot_initial_hash() = [] {};

  CPPUNIT_ASSERT(download->download()->hash_check(true));

  process_events();

  download->data()->slot_initial_hash() = callback;
  CPPUNIT_ASSERT(download->is_hash_checked());
}

void
add_downloads(int count) {
  for (int i = 0; i < count; i++) {
    auto download = new_download();

    control->core()->download_list()->insert(download);
    download->set_directory(temp_dir);
    mark_hash_checked(download);

    downloads.push_back(download);
  }
}

void
add_waiting_downloads(int count) {
  add_downloads(count);

  for (auto download : downloads)
    active->set_not_visible(download);
}

std::string
names(const core::View& view) {
  std::string result;

  for (auto itr = view.begin_visible(); itr != view.end_visible(); ++itr) {
    if (!result.empty())
      result += ',';

    result += itr->get()->info()->name().c_str();
  }

  return result;
}

std::string
refusal(const char* command, core::Download* download = downloads.front()) {
  try {
    rpc::call_command(command, torrent::Object(), rpc::make_target(download));
  } catch (const torrent::input_error& e) {
    return e.what();
  }

  return std::string();
}

void
set_max_active(int64_t value) {
  rpc::call_command("scheduler.max_active.set", value);
}

void
set_max_downloading(int64_t value) {
  rpc::call_command("scheduler.max_downloading.set", value);
}

void
mark_complete(std::initializer_list<int> indices) {
  for (int index : indices) {
    rpc::call_command_set_value("d.complete.set", 1, rpc::make_target(downloads[index]));
    downloading->filter_download(downloads[index]);
  }
}

void
finish_download(int index) {
  rpc::call_command("pieces.hash.on_completion.set", int64_t{0});
  rpc::call_command("session.on_completion.set", int64_t{0});

  downloads[index]->data()->slot_download_done()();
}

void
select_file(int index, torrent::priority_enum priority) {
  downloads[index]->file_list()->front()->set_priority(priority);
  downloads[index]->download()->update_priorities();
  process_events();
}

void
pause_download(int index) {
  control->core()->download_list()->pause(downloads[index]);
}

torrent::Object
cmd_event(const std::string& event, core::Download* download) {
  downloading->filter_download(download);

  if (event == "event.download.resumed" && on_resumed != nullptr)
    on_resumed(download);

  return torrent::Object();
}

void
erase_events() {
  for (const auto& event : events)
    rpc::commands.erase(rpc::commands.find(event));
}

torrent::Object
cmd_hook(core::Download* download, const torrent::Object&) {
  if (on_hook != nullptr)
    on_hook(download);

  return torrent::Object();
}

void
erase_current(core::Download* download) {
  auto entry = *started->begin_visible();

  control->core()->download_list()->erase_ptr(download);
  started->insert(entry);
  started->set_visible(download);
}

void
hide_last(core::Download*) {
  started->set_not_visible(downloads.back());
}

void
rotate_started(core::Download*) {
  auto first = started->begin_visible()->get();

  started->set_not_visible(first);
  started->set_visible(first);
}

void
add_hidden_entries(core::Download*) {
  for (int i = 0; i < 64; i++) {
    started->insert(nullptr);
  }
}

void
restore_to_active(core::Download* download) {
  active->set_visible(download);
}

void
restore_to_downloading(core::Download* download) {
  downloading->set_visible(download);
}

void
update_again(core::Download*) {
  nested_refusal = refusal("scheduler.simple.update");
}

void
insert_empty_slot() {
  started->insert(nullptr);
  started->set_visible(nullptr);
}

}

void
TestSchedulerSimple::setUp() {
  mock_redirect_defaults();

  torrent::initialize_main_thread();
  torrent::initialize();
  session::ThreadSession::create_thread();

  if (control == nullptr)
    control = new Control;

  if (!rpc::commands.has("d.name"))
    initialize_command_download();

  if (!rpc::commands.has("directory.default"))
    initialize_command_local();

  if (!rpc::commands.has("view.set_visible"))
    initialize_command_ui();

  if (!rpc::commands.has("scheduler.max_active"))
    initialize_command_scheduler();

  if (!rpc::commands.has("system.file.allocate"))
    initialize_command_system();

  if (!rpc::commands.has("throttle.min_uploads"))
    initialize_command_throttle();

  if (!rpc::commands.has(hook_command))
    CMD2_DL(hook_command, &cmd_hook);

  erase_events();

  for (const auto& event : events)
    CMD2_DL(event, [event](auto* download, auto) { return cmd_event(event, download); });

  downloads.clear();
  on_resumed = nullptr;
  on_hook    = nullptr;
  created    = 0;

  char path[] = "/tmp/rtorrent_test_scheduler_XXXXXX";
  CPPUNIT_ASSERT(mkdtemp(path) != nullptr);
  temp_dir = path;

  active      = *control->view_manager()->insert("active");
  downloading = *control->view_manager()->insert("scheduler_downloading");
  started     = *control->view_manager()->insert("started");

  // As in main.cc.
  rpc::parse_command_single(rpc::make_target(),
                            "view.filter = scheduler_downloading,((and,((not,((d.is_finished_with_selected)))),"
                            "((or,((d.is_active)),((and,((d.state)),((d.hashing)),((not,((d.hashing_failed))))))))))");

  set_max_active(10);
  set_max_downloading(-1);
}

void
TestSchedulerSimple::tearDown() {
  on_resumed = nullptr;
  on_hook    = nullptr;

  control->core()->download_list()->clear();
  control->view_manager()->clear();
  erase_events();

  session::ThreadSession::destroy_thread();
  torrent::cleanup();
  std::filesystem::remove_all(temp_dir);
}

void
TestSchedulerSimple::test_update_refuses_when_resumed_erases_current() {
  add_waiting_downloads(1);
  on_resumed = &erase_current;

  CPPUNIT_ASSERT_EQUAL(std::string(changed_message), refusal("scheduler.simple.update"));
}

void
TestSchedulerSimple::test_update_refuses_when_resumed_reorders_started() {
  add_waiting_downloads(3);
  on_resumed = &rotate_started;

  CPPUNIT_ASSERT_EQUAL(std::string(changed_message), refusal("scheduler.simple.update"));
  CPPUNIT_ASSERT_EQUAL(std::string("d1,d2,d0"), names(*started));
  CPPUNIT_ASSERT_EQUAL(std::string("d0"), names(*active));
}

void
TestSchedulerSimple::test_removed_refuses_when_resumed_hides_other() {
  add_waiting_downloads(3);
  on_resumed = &hide_last;

  CPPUNIT_ASSERT_EQUAL(std::string(changed_message), refusal("scheduler.simple.removed"));
  CPPUNIT_ASSERT_EQUAL(std::string("d0,d1"), names(*started));
}

void
TestSchedulerSimple::test_full_limit_ignores_started_changes() {
  add_waiting_downloads(3);
  set_max_active(1);
  on_resumed = &hide_last;

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.update"));
  CPPUNIT_ASSERT_EQUAL(std::string("d0,d1"), names(*started));
  CPPUNIT_ASSERT_EQUAL(std::string("d0"), names(*active));
}

void
TestSchedulerSimple::test_hidden_entries_do_not_refuse() {
  add_waiting_downloads(3);
  on_resumed = &add_hidden_entries;

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.update"));
  CPPUNIT_ASSERT_EQUAL(std::string("d0,d1,d2"), names(*active));
}

void
TestSchedulerSimple::test_update_skips_empty_slot() {
  add_waiting_downloads(1);
  refusal("scheduler.simple.update");
  insert_empty_slot();
  on_hook = &update_again;
  nested_refusal = "update did not run";

  core::View::base_type matches;
  started->filter_by(torrent::Object(std::string(hook_command) + "="), matches);

  CPPUNIT_ASSERT_EQUAL(std::string(), nested_refusal);
}

void
TestSchedulerSimple::test_removed_skips_empty_slot() {
  insert_empty_slot();
  add_waiting_downloads(2);
  set_max_active(1);

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.removed"));
  CPPUNIT_ASSERT_EQUAL(std::string("d0"), names(*active));
}

void
TestSchedulerSimple::test_pause_refuses_when_handler_restores_active() {
  add_downloads(3);
  set_max_active(1);
  active->set_event_removed(torrent::Object(std::string(hook_command) + "="));
  on_hook = &restore_to_active;

  CPPUNIT_ASSERT_EQUAL(std::string(shrink_message), refusal("scheduler.simple.update"));
  CPPUNIT_ASSERT_EQUAL(std::string("d1,d2,d0"), names(*active));
}

void
TestSchedulerSimple::test_unlimited_and_zero_limits() {
  add_waiting_downloads(3);
  set_max_active(-1);

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.update"));
  CPPUNIT_ASSERT_EQUAL(std::string("d0,d1,d2"), names(*active));

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.removed"));
  CPPUNIT_ASSERT_EQUAL(std::string("d1,d2"), names(*active));

  set_max_active(0);

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.update"));
  CPPUNIT_ASSERT_EQUAL(std::string(), names(*active));
}

void
TestSchedulerSimple::test_max_downloading_skips_only_unfinished() {
  add_waiting_downloads(5);
  mark_complete({1, 4});
  set_max_downloading(2);

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.update"));
  CPPUNIT_ASSERT_EQUAL(std::string("d0,d1,d2,d4"), names(*active));
}

void
TestSchedulerSimple::test_max_downloading_added_holds_back_only_unfinished() {
  add_waiting_downloads(3);
  mark_complete({2});
  set_max_downloading(1);

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.added", downloads[0]));
  CPPUNIT_ASSERT_EQUAL(std::string("d0"), names(*active));

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.added", downloads[1]));
  CPPUNIT_ASSERT_EQUAL(std::string("d0"), names(*active));

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.added", downloads[2]));
  CPPUNIT_ASSERT_EQUAL(std::string("d0,d2"), names(*active));
}

void
TestSchedulerSimple::test_max_downloading_removed_starts_next_unfinished() {
  add_waiting_downloads(5);
  mark_complete({4});
  set_max_active(-1);
  set_max_downloading(2);

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.update"));
  CPPUNIT_ASSERT_EQUAL(std::string("d0,d1,d4"), names(*active));

  // Without an active limit a finished download is only inactive because the user paused it.
  pause_download(4);
  started->set_not_visible(downloads[0]);

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.removed", downloads[0]));
  CPPUNIT_ASSERT_EQUAL(std::string("d1,d2"), names(*active));
}

void
TestSchedulerSimple::test_finished_starts_next_unfinished() {
  add_waiting_downloads(4);
  mark_complete({3});
  set_max_downloading(1);

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.update"));
  CPPUNIT_ASSERT_EQUAL(std::string("d0,d3"), names(*active));

  pause_download(3);
  mark_complete({0});

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.finished"));
  CPPUNIT_ASSERT_EQUAL(std::string("d0,d1"), names(*active));
}

void
TestSchedulerSimple::test_finished_respects_max_active() {
  add_waiting_downloads(2);
  mark_complete({0});
  set_max_active(1);
  set_max_downloading(1);

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.update"));
  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.finished"));
  CPPUNIT_ASSERT_EQUAL(std::string("d0"), names(*active));
}

void
TestSchedulerSimple::test_finished_does_nothing_without_max_downloading() {
  add_waiting_downloads(2);

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.finished"));
  CPPUNIT_ASSERT_EQUAL(std::string(), names(*active));
}

void
TestSchedulerSimple::test_update_replaces_excess_unfinished() {
  add_waiting_downloads(5);
  mark_complete({3, 4});
  set_max_active(3);

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.update"));
  CPPUNIT_ASSERT_EQUAL(std::string("d0,d1,d2"), names(*active));

  set_max_downloading(1);

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.update"));
  CPPUNIT_ASSERT_EQUAL(std::string("d2,d3,d4"), names(*active));

  set_max_downloading(0);

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.update"));
  CPPUNIT_ASSERT_EQUAL(std::string("d3,d4"), names(*active));
}

void
TestSchedulerSimple::test_pause_refuses_when_handler_restores_downloading() {
  add_waiting_downloads(3);

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.update"));
  CPPUNIT_ASSERT_EQUAL(std::string("d0,d1,d2"), names(*downloading));

  set_max_downloading(1);
  downloading->set_event_removed(torrent::Object(std::string(hook_command) + "="));
  on_hook = &restore_to_downloading;

  CPPUNIT_ASSERT_EQUAL(std::string(excess_message), refusal("scheduler.simple.update"));
  CPPUNIT_ASSERT_EQUAL(std::string("d1,d2,d0"), names(*downloading));
}

void
TestSchedulerSimple::test_finishing_starts_next_unfinished() {
  add_waiting_downloads(3);
  set_max_downloading(1);

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.update"));
  CPPUNIT_ASSERT_EQUAL(std::string("d0"), names(*active));

  finish_download(0);
  CPPUNIT_ASSERT_EQUAL(std::string("d0,d1"), names(*active));
}

void
TestSchedulerSimple::test_finishing_after_hash_check_respects_max_active() {
  add_waiting_downloads(3);
  mark_complete({1});
  set_max_active(2);
  set_max_downloading(1);

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.added", downloads[1]));
  CPPUNIT_ASSERT_EQUAL(std::string("d1"), names(*active));

  // The hash check on completion takes a download out of 'active' until it is confirmed finished.
  finish_download(0);
  CPPUNIT_ASSERT_EQUAL(std::string("d1,d0"), names(*active));
}

void
TestSchedulerSimple::test_hash_check_on_completion_takes_no_slot() {
  add_waiting_downloads(2);
  set_max_downloading(1);

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.update"));
  CPPUNIT_ASSERT_EQUAL(std::string("d0"), names(*active));

  rpc::call_command("pieces.hash.on_completion.set", int64_t{1});
  downloads[0]->data()->slot_download_done()();

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.update"));
  CPPUNIT_ASSERT_EQUAL(std::string("d1"), names(*downloading));
}

void
TestSchedulerSimple::test_hash_check_of_finished_takes_no_slot() {
  add_waiting_downloads(2);
  set_max_downloading(1);

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.added", downloads[1]));

  mark_complete({0});
  downloads[0]->download()->close();
  mark_hash_checked(downloads[0], true);
  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.added", downloads[0]));
  CPPUNIT_ASSERT_EQUAL(std::string("d1,d0"), names(*active));

  rpc::call_command("d.complete.set", int64_t{0}, rpc::make_target(downloads[0]));
  control->core()->download_list()->check_hash(downloads[0]);

  mark_hash_checked(downloads[0]);
  CPPUNIT_ASSERT(downloads[0]->data()->is_not_partially_done());

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.update"));
  CPPUNIT_ASSERT_EQUAL(std::string("d1"), names(*active));

  set_max_downloading(0);

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.update"));
  CPPUNIT_ASSERT_EQUAL(int64_t{3}, rpc::call_command_value("d.hashing", rpc::make_target(downloads[0])));
}

void
TestSchedulerSimple::test_pausing_frees_slot() {
  add_waiting_downloads(2);
  set_max_downloading(1);

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.update"));
  CPPUNIT_ASSERT_EQUAL(std::string("d0"), names(*active));

  pause_download(0);

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.added", downloads[1]));
  CPPUNIT_ASSERT_EQUAL(std::string("d1"), names(*active));
}

void
TestSchedulerSimple::test_pausing_keeps_views_equal_when_handler_resumes() {
  add_waiting_downloads(1);
  set_max_downloading(1);

  downloads[0]->download()->close();

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.update"));
  CPPUNIT_ASSERT_EQUAL(std::string("d0"), names(*active));

  downloading->set_event_removed(torrent::Object(std::string("scheduler.simple.update=")));
  pause_download(0);

  CPPUNIT_ASSERT_EQUAL(names(*active), names(*downloading));
}

void
TestSchedulerSimple::test_update_restarts_download_that_stopped_without_pause() {
  add_waiting_downloads(2);
  set_max_downloading(1);

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.update"));

  // As after 'd.directory.set' or a storage error.
  downloads[0]->download()->stop(0);
  downloads[0]->download()->close();
  CPPUNIT_ASSERT_EQUAL(int64_t{0}, rpc::call_command_value("d.hashing", rpc::make_target(downloads[0])));

  // The files are hash checked before it starts.
  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.update"));
  CPPUNIT_ASSERT_EQUAL(int64_t{1}, rpc::call_command_value("d.hashing", rpc::make_target(downloads[0])));
  CPPUNIT_ASSERT_EQUAL(std::string("d0"), names(*active));
}

void
TestSchedulerSimple::test_added_replaces_download_that_stopped_without_pause() {
  add_waiting_downloads(2);
  set_max_downloading(1);

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.added", downloads[0]));
  downloads[0]->download()->stop(0);

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.added", downloads[1]));
  CPPUNIT_ASSERT(downloads[1]->is_active());
  CPPUNIT_ASSERT_EQUAL(std::string("d1"), names(*downloading));
}

void
TestSchedulerSimple::test_update_keeps_others_when_download_stopped_without_pause() {
  add_waiting_downloads(2);
  set_max_downloading(2);

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.update"));
  downloads[0]->download()->stop(0);
  set_max_downloading(1);

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.update"));
  CPPUNIT_ASSERT(downloads[1]->is_active());
  CPPUNIT_ASSERT_EQUAL(std::string("d1"), names(*downloading));
}

void
TestSchedulerSimple::test_failed_start_starts_next_unfinished() {
  add_waiting_downloads(2);
  set_max_downloading(1);
  rpc::call_command("d.connection_leech.set", std::string("no_such_type"), rpc::make_target(downloads[0]));

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.update"));
  CPPUNIT_ASSERT_EQUAL(std::string("d1"), names(*active));
  CPPUNIT_ASSERT_EQUAL(std::string("d1"), names(*downloading));
}

void
TestSchedulerSimple::test_hash_failure_starts_next_unfinished() {
  add_waiting_downloads(2);
  set_max_downloading(1);

  downloads[0]->download()->close();

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.update"));
  CPPUNIT_ASSERT_EQUAL(std::string("d0"), names(*active));

  // The hash check found no usable result.
  downloads[0]->data()->slot_initial_hash()();

  CPPUNIT_ASSERT(downloads[0]->is_hash_failed());
  CPPUNIT_ASSERT_EQUAL(std::string("d1"), names(*active));
}

void
TestSchedulerSimple::test_hash_failure_frees_slot_in_active_handler() {
  add_waiting_downloads(3);
  mark_complete({2});
  set_max_active(1);
  set_max_downloading(1);

  downloads[0]->download()->close();

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.update"));
  CPPUNIT_ASSERT_EQUAL(std::string("d0"), names(*active));

  active->set_event_removed(torrent::Object(std::string("scheduler.simple.update=")));
  downloads[0]->data()->slot_initial_hash()();

  CPPUNIT_ASSERT(downloads[0]->is_hash_failed());
  CPPUNIT_ASSERT_EQUAL(std::string("d1"), names(*active));
}

void
TestSchedulerSimple::test_hash_done_starts_next_unfinished() {
  add_waiting_downloads(2);
  set_max_downloading(1);

  downloads[0]->download()->close();

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.update"));
  CPPUNIT_ASSERT_EQUAL(std::string("d0"), names(*active));

  // The hash check finds every chunk.
  mark_hash_checked(downloads[0], true);
  downloads[0]->data()->slot_initial_hash()();

  CPPUNIT_ASSERT(downloads[0]->is_seeding());
  CPPUNIT_ASSERT_EQUAL(std::string("d0,d1"), names(*active));
}

void
TestSchedulerSimple::test_partially_done_starts_next_unfinished() {
  add_waiting_downloads(3);
  set_max_downloading(1);

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.update"));
  CPPUNIT_ASSERT_EQUAL(std::string("d0"), names(*active));

  select_file(0, torrent::PRIORITY_OFF);
  CPPUNIT_ASSERT_EQUAL(std::string("d0,d1"), names(*active));

  pause_download(0);

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.added", downloads[0]));
  CPPUNIT_ASSERT_EQUAL(std::string("d1,d0"), names(*active));
}

void
TestSchedulerSimple::test_selecting_files_updates_downloading() {
  add_waiting_downloads(1);

  CPPUNIT_ASSERT_EQUAL(std::string(), refusal("scheduler.simple.update"));
  CPPUNIT_ASSERT_EQUAL(std::string("d0"), names(*downloading));

  select_file(0, torrent::PRIORITY_OFF);
  CPPUNIT_ASSERT_EQUAL(std::string(), names(*downloading));

  select_file(0, torrent::PRIORITY_NORMAL);
  CPPUNIT_ASSERT_EQUAL(std::string("d0"), names(*downloading));
}

void
TestSchedulerSimple::test_refusal_from_started_event_is_logged() {
  add_waiting_downloads(3);
  on_resumed = &hide_last;
  started->set_event_added(torrent::Object("scheduler.simple.update="));

  auto log = torrent::log_open_log_buffer(log_name);
  torrent::log_add_group_output(torrent::LOG_ERRORS, log_name);

  auto set_cached_time = &ThreadAccess::set_cached_time;
  log_advance += std::chrono::minutes(2);
  (torrent::this_thread::thread()->*set_cached_time)(torrent::this_thread::cached_time() + log_advance);

  started->set_not_visible(downloads[1]);
  started->set_visible(downloads[1]);

  CPPUNIT_ASSERT_EQUAL(size_t(1), log->size());
  CPPUNIT_ASSERT(log->front().message.starts_with("Event command caught input_error: ignored:"));
  CPPUNIT_ASSERT(log->front().message.ends_with(" : " + std::string(changed_message)));
}
