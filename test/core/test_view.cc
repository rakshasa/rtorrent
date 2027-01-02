#include "config.h"

#include "test/core/test_view.h"

#include <algorithm>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>
#include <cppunit/TestAssert.h>
#include <torrent/data/download_data.h>
#include <torrent/data/file_list.h>
#include <torrent/download/resume.h>
#include <torrent/exceptions.h>
#include <torrent/object.h>
#include <torrent/runtime/download_manager.h>
#include <torrent/system/scheduler.h>
#include <torrent/system/thread.h>
#include <torrent/torrent.h>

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

CPPUNIT_TEST_SUITE_REGISTRATION(TestView);

void initialize_command_events();
void initialize_command_download();
void initialize_command_system();

namespace {

void
set_test_bitfield(torrent::download::Download download, bool complete) {
  auto resume = torrent::Object::create_map();
  resume.insert_key("bitfield", complete ? download.file_list()->bitfield()->size_bits() : 0);
  CPPUNIT_ASSERT(torrent::download::resume_load_bitfield(download, resume));
}

struct TestThreadAccess : torrent::system::Thread {
  using torrent::system::Thread::process_events_without_cached_time;
};

const char* filter_command  = "test.view.filter";
const char* compare_command = "test.view.compare";
const char* name_command    = "test.view.name";
const char* added_command   = "test.view.event_added";
const char* removed_command = "test.view.event_removed";

std::vector<core::Download*> test_downloads;

std::set<core::Download*>      matches_filter;
std::map<core::Download*, int> sort_rank;
std::vector<core::Download*>   added_events;
std::vector<core::Download*>   removed_events;

// Each runs once, from the next filter, comparator or event command.
std::function<void(core::Download*)> filter_action;
std::function<void()>                compare_action;
std::function<void(core::Download*)> added_action;
std::function<void(core::Download*)> removed_action;

// Runs from every comparator command, until cleared.
std::function<void()> every_compare_action;

core::Download*
new_download() {
  torrent::Object info = torrent::Object::create_map();
  info.insert_key("name", "test_view_" + std::to_string(test_downloads.size()));
  info.insert_key("length", int64_t{16});
  info.insert_key("piece length", int64_t{262144});
  info.insert_key("pieces", std::string(20, char(0)));

  auto object = new torrent::Object(torrent::Object::create_map());
  object->insert_key("info", info);
  object->insert_key("rtorrent", torrent::Object::create_map());

  auto download = new core::Download(torrent::runtime::download_manager()->add_new(std::unique_ptr<torrent::Object>(object), 0));
  test_downloads.push_back(download);

  return download;
}

// A download only the test holds, for a view outside the view manager.
std::shared_ptr<core::Download>
make_download() {
  return std::shared_ptr<core::Download>(new_download(), [](core::Download* download) {
      torrent::runtime::download_manager()->remove(*download->download());
      delete download;
    });
}

// A download owned by the download list, and so held by every managed view.
core::Download*
insert_download() {
  auto download = new_download();
  control->core()->download_list()->insert(download);
  return download;
}

core::View*
insert_view(const std::string& name) {
  return *control->view_manager()->insert(name);
}

// Renders a dispatch list as "d0,d2" so a failure names the downloads the
// handler saw, not just how many there were.
std::string
describe(const std::vector<core::Download*>& downloads) {
  std::string result;

  for (const auto& download : downloads) {
    auto itr = std::find(test_downloads.begin(), test_downloads.end(), download);

    if (!result.empty())
      result += ',';

    result += 'd' + std::to_string(std::distance(test_downloads.begin(), itr));
  }

  return result;
}

std::string
describe_visible(const core::View& view) {
  std::vector<core::Download*> downloads;

  for (auto itr = view.begin_visible(); itr != view.end_visible(); ++itr)
    downloads.push_back(itr->get());

  return describe(downloads);
}

// Returns '1' when the view lock refused the action, '0' when it ran.
char
refused(const std::function<void()>& action) {
  try {
    action();
  } catch (const torrent::input_error& e) {
    CPPUNIT_ASSERT_EQUAL(std::string("View filter and sort commands cannot change views or downloads."), std::string(e.what()));
    return '1';
  }

  return '0';
}

torrent::Object
cmd_filter(core::Download* download, const torrent::Object&) {
  if (filter_action)
    std::exchange(filter_action, {})(download);

  return torrent::Object(static_cast<int64_t>(matches_filter.count(download)));
}

torrent::Object
cmd_compare(rpc::target_type target, const torrent::Object&) {
  if (compare_action)
    std::exchange(compare_action, {})();

  if (every_compare_action)
    every_compare_action();

  auto left  = static_cast<core::Download*>(target.second);
  auto right = static_cast<core::Download*>(target.third);

  return torrent::Object(static_cast<int64_t>(sort_rank[left] < sort_rank[right]));
}

// Reads the target, as a typical filter condition does.
torrent::Object
cmd_name(core::Download* download, const torrent::Object&) {
  return torrent::Object(std::string(download->info()->name().c_str()));
}

torrent::Object
cmd_event_added(core::Download* download, const torrent::Object&) {
  added_events.push_back(download);

  if (added_action)
    std::exchange(added_action, {})(download);

  return torrent::Object();
}

torrent::Object
cmd_event_removed(core::Download* download, const torrent::Object&) {
  removed_events.push_back(download);

  if (removed_action)
    std::exchange(removed_action, {})(download);

  return torrent::Object();
}

torrent::Object
command_object(const char* command) {
  return torrent::Object(std::string(command) + "=");
}

} // namespace

void
TestView::setUp() {
  test_fixture::setUp();
  mock_redirect_defaults();

  // Torrent-backed downloads need libtorrent's main thread and manager, and
  // DownloadList::erase() the session manager, which has no path here.
  torrent::initialize_main_thread();
  torrent::initialize();
  session::ThreadSession::create_thread();

  if (control == nullptr)
    control = new Control;

  if (!rpc::commands.has("d.open"))
    initialize_command_download();

  if (!rpc::commands.has("system.file.allocate"))
    initialize_command_system();

  if (!rpc::commands.has("d.multicall"))
    initialize_command_events();

  if (!rpc::commands.has(filter_command)) {
    CMD2_DL(filter_command, &cmd_filter);
    CMD2_ANY(compare_command, &cmd_compare);
    CMD2_DL(name_command, &cmd_name);
    CMD2_DL(added_command, &cmd_event_added);
    CMD2_DL(removed_command, &cmd_event_removed);
  }

  test_downloads.clear();
  matches_filter.clear();
  sort_rank.clear();
  added_events.clear();
  removed_events.clear();

  filter_action  = {};
  compare_action = {};
  added_action   = {};
  removed_action = {};
}

void
TestView::tearDown() {
  every_compare_action = {};

  control->core()->download_list()->clear();
  control->view_manager()->clear();

  session::ThreadSession::destroy_thread();
  torrent::cleanup();

  test_fixture::tearDown();
}

// d0 and d1 start visible and stop matching, d2 and d3 start filtered out and
// start matching. The two halves are the same size on purpose: a test that
// only counted the dispatches would pass even if both events were sent over
// the same half of the changed range.
void
TestView::test_filter_dispatches_events_to_the_right_downloads() {
  core::View view;
  view.initialize("test_view");

  auto d0 = make_download();
  auto d1 = make_download();
  auto d2 = make_download();
  auto d3 = make_download();

  view.insert(d0);
  view.insert(d1);
  view.insert(d2);
  view.insert(d3);

  view.set_visible(d0.get());
  view.set_visible(d1.get());

  CPPUNIT_ASSERT_EQUAL(core::View::size_type(2), view.size_visible());

  matches_filter = {d2.get(), d3.get()};

  view.set_filter(command_object(filter_command));
  view.set_event_added(command_object(added_command));
  view.set_event_removed(command_object(removed_command));

  added_events.clear();
  removed_events.clear();

  view.filter();

  CPPUNIT_ASSERT_EQUAL(std::string("d2,d3"), describe(added_events));
  CPPUNIT_ASSERT_EQUAL(std::string("d0,d1"), describe(removed_events));

  CPPUNIT_ASSERT_EQUAL(core::View::size_type(2), view.size_visible());
  CPPUNIT_ASSERT(*view.begin_visible() == d2);
  CPPUNIT_ASSERT(*(view.begin_visible() + 1) == d3);
}

// Sort, filter, sorted insertion and erase without side effects in the
// commands behave as before.
void
TestView::test_sort_filter_and_erase() {
  auto d0 = insert_download();
  auto d1 = insert_download();
  auto d2 = insert_download();
  auto view = insert_view("test_view");

  sort_rank = {{d0, 2}, {d1, 0}, {d2, 1}};

  view->set_sort_current(command_object(compare_command));
  view->set_sort_new(command_object(compare_command));
  view->sort();

  CPPUNIT_ASSERT_EQUAL(std::string("d1,d2,d0"), describe_visible(*view));

  matches_filter = {d0, d2};

  view->set_filter(command_object(filter_command));
  view->set_event_added(command_object(added_command));
  view->set_event_removed(command_object(removed_command));
  view->filter();

  CPPUNIT_ASSERT_EQUAL(std::string("d2,d0"), describe_visible(*view));
  CPPUNIT_ASSERT_EQUAL(std::string("d1"), describe(removed_events));

  matches_filter.insert(d1);
  view->filter_download(d1);

  CPPUNIT_ASSERT_EQUAL(std::string("d1,d2,d0"), describe_visible(*view));
  CPPUNIT_ASSERT_EQUAL(std::string("d1"), describe(added_events));

  control->core()->download_list()->erase_ptr(d2);

  CPPUNIT_ASSERT_EQUAL(std::string("d1,d0"), describe_visible(*view));
  CPPUNIT_ASSERT_EQUAL(std::string("d1,d2"), describe(removed_events));
  CPPUNIT_ASSERT_EQUAL(size_t(2), control->core()->download_list()->size());
}

void
TestView::test_batch_sort_new() {
  auto* view = insert_view("test_view");
  view->set_sort_new(command_object(compare_command));
  view->set_sort_current(command_object(compare_command));

  int comparisons = 0;
  every_compare_action = [&] { ++comparisons; };

  control->view_manager()->disable_sorting();
  auto* d0 = insert_download();
  auto* d1 = insert_download();

  auto* other = insert_view("other");
  other->set_sort_new(command_object(compare_command));
  auto* d2 = insert_download();
  auto* d3 = insert_download();

  sort_rank = {{d0, 1}, {d1, 0}, {d2, 0}, {d3, 0}};
  view->set_focus(view->begin_visible());
  view->set_not_visible(d1);
  view->sort();

  CPPUNIT_ASSERT_EQUAL(0, comparisons);
  CPPUNIT_ASSERT_EQUAL(std::string("d0,d2,d3"), describe_visible(*view));
  CPPUNIT_ASSERT_EQUAL(std::string("d0,d1,d2,d3"), describe_visible(*other));

  control->view_manager()->enable_sorting();
  CPPUNIT_ASSERT(comparisons > 0);
  CPPUNIT_ASSERT_EQUAL(std::string("d2,d3,d0"), describe_visible(*view));
  CPPUNIT_ASSERT_EQUAL(std::string("d1,d2,d3,d0"), describe_visible(*other));
  CPPUNIT_ASSERT(view->focus() == view->end_visible() - 1);

  view->set_visible(d1);
  CPPUNIT_ASSERT_EQUAL(std::string("d2,d3,d1,d0"), describe_visible(*view));
  CPPUNIT_ASSERT(view->focus() == view->end_visible() - 1);
}

void
TestView::test_insert_before_filtered_entries() {
  auto* view = insert_view("test_view");
  auto* d0   = insert_download();
  auto* d1   = insert_download();

  view->set_sort_current(command_object(compare_command));
  view->set_not_visible(d1);
  view->set_focus(view->begin_visible());
  auto* d2 = insert_download();

  CPPUNIT_ASSERT_EQUAL(std::string("d0,d2"), describe_visible(*view));
  CPPUNIT_ASSERT_EQUAL(size_t{1}, view->size_not_visible());
  CPPUNIT_ASSERT_EQUAL(d1, view->begin_filtered()->get());
  CPPUNIT_ASSERT(view->focus() == view->begin_visible());

  sort_rank = {{d0, 2}, {d1, 0}, {d2, 1}};
  view->set_visible(d1);
  CPPUNIT_ASSERT_EQUAL(std::string("d0,d2,d1"), describe_visible(*view));
  view->sort();
  CPPUNIT_ASSERT_EQUAL(std::string("d1,d2,d0"), describe_visible(*view));
}

void
TestView::test_filter_download_lookup() {
  core::View view;
  view.initialize("test_view");
  view.set_event_added(command_object(added_command));

  auto d0 = make_download();
  auto d1 = make_download();
  CPPUNIT_ASSERT_THROW(view.filter_download(d0.get()), torrent::internal_error);

  view.insert(d0);
  view.filter_download(d0.get());
  CPPUNIT_ASSERT_THROW(view.filter_download(d1.get()), torrent::internal_error);

  view.insert(d1);
  view.filter_download(d1.get());
  CPPUNIT_ASSERT_EQUAL(std::string("d0,d1"), describe_visible(view));

  view.filter_download(d0.get());
  CPPUNIT_ASSERT_EQUAL(std::string("d1,d0"), describe_visible(view));
  CPPUNIT_ASSERT_EQUAL(std::string("d0,d1"), describe(added_events));
}

void
TestView::test_sort_refuses_view_changes() {
  auto d0 = insert_download();
  auto d1 = insert_download();
  auto other = insert_view("test_other");

  core::View view;
  view.initialize("test_view");

  sort_rank = {{d0, 1}, {d1, 0}};

  std::string refusals;

  compare_action = [&]() {
    refusals += refused([&] { control->view_manager()->insert("test_added"); });
    refusals += refused([&] { control->core()->download_list()->erase_ptr(d0); });
    refusals += refused([&] { other->set_not_visible(d0); });
    refusals += refused([&] { other->filter(); });
    refusals += refused([&] { view.sort(); });
    refusals += refused([&] { view.set_sort_current(torrent::Object()); });
  };

  view.set_sort_current(command_object(compare_command));
  view.sort();

  CPPUNIT_ASSERT_EQUAL(std::string("111111"), refusals);
  CPPUNIT_ASSERT_EQUAL(std::string("d1,d0"), describe_visible(view));
  CPPUNIT_ASSERT_EQUAL(std::string("d0,d1"), describe_visible(*other));
  CPPUNIT_ASSERT_EQUAL(size_t(1), control->view_manager()->size());
  CPPUNIT_ASSERT_EQUAL(size_t(2), control->core()->download_list()->size());
}

void
TestView::test_changed_callback_coalesces_and_is_cancelled() {
  int changed{};
  std::string order;
  auto process = &TestThreadAccess::process_events_without_cached_time;

  {
    core::View view;
    view.initialize("deferred-test");
    view.signal_changed().push_back([&] {
        ++changed;
        order += 'v';
      });
    view.set_focus(view.end_visible());
    torrent::main_thread::callback([&] { order += 'x'; });
    view.set_focus(view.end_visible());
    CPPUNIT_ASSERT_EQUAL(0, changed);
    (torrent::main_thread::thread()->*process)();
    CPPUNIT_ASSERT_EQUAL(1, changed);
    CPPUNIT_ASSERT_EQUAL(std::string("vx"), order);
    view.set_focus(view.end_visible());
  }

  (torrent::main_thread::thread()->*process)();
  CPPUNIT_ASSERT_EQUAL(1, changed);
}

void
TestView::test_filter_refuses_view_changes() {
  auto d0 = insert_download();
  auto d1 = insert_download();
  d1->set_initial_directory("/dev/null");
  d1->download()->open();
  set_test_bitfield(*d1->download(), true);
  d1->data()->slot_initial_hash() = [] {};
  CPPUNIT_ASSERT(d1->download()->hash_check(true));
  auto process = &TestThreadAccess::process_events_without_cached_time;
  (torrent::main_thread::thread()->*process)();
  CPPUNIT_ASSERT(d1->is_hash_checked());
  CPPUNIT_ASSERT(d1->is_done());
  d1->set_message("sentinel");

  core::View view;
  view.initialize("test_view");

  matches_filter = {d0, d1};

  std::string refusals;

  filter_action = [&](core::Download*) {
    refusals += refused([&] { control->core()->download_list()->erase_ptr(d1); });
    refusals += refused([&] { control->core()->download_list()->close_throw(d1); });
    refusals += refused([&] { control->core()->download_list()->open_throw(d1); });
    refusals += refused([&] { control->core()->download_list()->close_files(d1); });
    refusals += refused([&] { d1->set_base_directory("test"); });
    refusals += refused([&] { rpc::call_command("d.open", torrent::Object(), rpc::make_target(d1)); });
    refusals += refused([&] { rpc::call_command("d.directory.base.set", torrent::Object("test"), rpc::make_target(d1)); });
    refusals += refused([&] { control->core()->download_list()->close_directly(d1); });
    refusals += refused([&] { control->core()->download_list()->check_hash(d1); });
    refusals += refused([&] { control->core()->download_list()->pause(d1); });
    refusals += refused([&] { control->core()->download_list()->resume(d1); });
    refusals += refused([&] { control->view_manager()->insert("test_added"); });
    refusals += refused([&] { view.filter_download(d1); });
    refusals += refused([&] { view.set_visible(d1); });
    refusals += refused([&] { view.set_filter(torrent::Object()); });
    refusals += refused([&] { view.set_filter_temp(torrent::Object()); });
  };

  view.set_filter(command_object(filter_command));
  view.filter();

  CPPUNIT_ASSERT_EQUAL(std::string("1111111111111111"), refusals);
  CPPUNIT_ASSERT_EQUAL(std::string("sentinel"), d1->message());
  CPPUNIT_ASSERT_EQUAL(std::string("d0,d1"), describe_visible(view));
  CPPUNIT_ASSERT_EQUAL(size_t(0), control->view_manager()->size());
  CPPUNIT_ASSERT_EQUAL(size_t(2), control->core()->download_list()->size());
}

// The insertion comparator of set_visible() and filter_download() runs
// locked as well.
void
TestView::test_insert_refuses_view_changes() {
  auto d0 = insert_download();
  auto d1 = insert_download();

  core::View view;
  view.initialize("test_view");
  view.set_not_visible(d1);

  sort_rank = {{d0, 1}, {d1, 0}};

  std::string refusals;

  compare_action = [&]() {
    refusals += refused([&] { control->core()->download_list()->erase_ptr(d0); });
    refusals += refused([&] { control->view_manager()->insert("test_added"); });
    refusals += refused([&] { view.set_not_visible(d0); });
    refusals += refused([&] { view.set_sort_new(torrent::Object()); });
  };

  view.set_sort_new(command_object(compare_command));
  view.set_visible(d1);

  CPPUNIT_ASSERT_EQUAL(std::string("1111"), refusals);
  CPPUNIT_ASSERT_EQUAL(std::string("d1,d0"), describe_visible(view));
  CPPUNIT_ASSERT_EQUAL(size_t(2), control->core()->download_list()->size());
}

// Events run after the filter commands, so a handler may change downloads and
// views, as 'd.stop' does through 'view.set_visible=stopped'. A download an
// earlier handler erased gets no event.
void
TestView::test_filter_events_may_change_views() {
  auto d0 = insert_download();
  auto d1 = insert_download();
  auto d2 = insert_download();
  auto view    = insert_view("test_view");
  auto stopped = insert_view("test_stopped");

  for (auto download : {d0, d1, d2})
    stopped->set_not_visible(download);

  view->set_filter(command_object(filter_command));
  view->set_event_removed(command_object(removed_command));

  removed_action = [&](core::Download* download) {
    stopped->set_visible(download);
    view->filter_download(download);
    control->core()->download_list()->erase_ptr(d1);
  };

  view->filter();

  CPPUNIT_ASSERT_EQUAL(std::string("d0,d2"), describe(removed_events));
  CPPUNIT_ASSERT_EQUAL(std::string("d0"), describe_visible(*stopped));
  CPPUNIT_ASSERT_EQUAL(core::View::size_type(0), view->size_visible());
  CPPUNIT_ASSERT_EQUAL(size_t(2), control->core()->download_list()->size());
}

// An erase handler that adds a view stops the erase with an internal error,
// before the new view could keep the erased download.
void
TestView::test_erase_refuses_added_view() {
  auto d0 = insert_download();
  auto d1 = insert_download();
  auto view = insert_view("test_view");

  view->set_event_removed(command_object(removed_command));

  removed_action = [](core::Download*) { control->view_manager()->insert("test_added"); };

  CPPUNIT_ASSERT_THROW(control->core()->download_list()->erase_ptr(d0), torrent::internal_error);

  CPPUNIT_ASSERT(d0->is_erasing());
  CPPUNIT_ASSERT_EQUAL(std::string("d1"), describe_visible(*view));
  CPPUNIT_ASSERT_EQUAL(size_t(2), control->core()->download_list()->size());
  CPPUNIT_ASSERT_EQUAL(size_t(2), control->view_manager()->size());
}

// An event of the first view erases the download while DownloadList::insert()
// still has views left to filter it in.
void
TestView::test_insert_stops_at_erased_download() {
  auto first = insert_view("test_first");
  insert_view("test_second");

  first->set_event_added(command_object(added_command));

  added_action = [](core::Download* download) { control->core()->download_list()->erase_ptr(download); };

  auto list = control->core()->download_list();

  CPPUNIT_ASSERT(list->insert(new_download()) == list->end());
  CPPUNIT_ASSERT_EQUAL(std::string("d0"), describe(added_events));
  CPPUNIT_ASSERT_EQUAL(size_t(0), list->size());
}

// A comparator may read the view it sorts, while std::stable_sort holds some
// of its entries outside and leaves moved-from ones in their place. The
// commands that read a view skip those entries, also when no command would
// use them.
void
TestView::test_multicall_skips_moved_entries() {
  auto d0 = insert_download();
  auto d1 = insert_download();
  auto d2 = insert_download();
  auto view = insert_view("test_view");

  sort_rank = {{d0, 0}, {d1, 1}, {d2, 2}};
  matches_filter = {nullptr, d0, d1, d2};

  size_t comparisons  = 0;
  size_t wrong_counts = 0;

  every_compare_action = [&]() {
    comparisons++;

    size_t present = std::count_if(view->begin_visible(), view->end_visible(), [](const auto& d) { return d != nullptr; });

    auto args = torrent::Object::create_list();
    args.as_list().push_back(std::string("test_view"));
    wrong_counts += rpc::call_command("d.multicall", args).as_list().size() != present;
    wrong_counts += rpc::call_command("download_list", args).as_list().size() != present;

    args.as_list().push_back(command_object(filter_command));
    wrong_counts += rpc::call_command("d.multicall.filtered", args).as_list().size() != present;

    args.as_list().back() = command_object(name_command);
    wrong_counts += rpc::call_command("d.multicall.filtered", args).as_list().size() != present;
  };

  view->set_sort_current(command_object(compare_command));
  view->sort();

  CPPUNIT_ASSERT(comparisons > 0);
  CPPUNIT_ASSERT_EQUAL(size_t{0}, wrong_counts);
  CPPUNIT_ASSERT_EQUAL(std::string("d0,d1,d2"), describe_visible(*view));
}
