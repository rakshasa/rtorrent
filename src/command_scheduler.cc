#include "config.h"

#include <sys/types.h>
#include <torrent/exceptions.h>

#include "core/manager.h"
#include "core/download.h"
#include "core/download_list.h"
#include "core/view.h"
#include "core/view_manager.h"

#include "globals.h"
#include "control.h"
#include "command_helpers.h"

// For downloads that stop without an event. Filtering the whole view would add finished ones being rechecked.
static void
drop_stopped(core::View* downloading) {
  for (const auto& download : core::View::base_type(downloading->begin_visible(), downloading->end_visible())) {
    if (!download->lifetime().expired())
      downloading->filter_download(download.get());
  }
}

static bool
has_download_slot() {
  auto*    downloading     = control->view_manager()->find_ptr_throw("scheduler_downloading");
  uint64_t max_downloading = rpc::call_command_value("scheduler.max_downloading");

  if (downloading->size_visible() >= max_downloading)
    drop_stopped(downloading);

  return downloading->size_visible() < max_downloading;
}

static void
pause_excess(core::View* view, uint64_t max_size) {
  while (view->size_visible() > max_size) {
    auto size = view->size_visible();

    control->core()->download_list()->pause(view->begin_visible()->get());

    if (view->size_visible() >= size)
      throw torrent::input_error("Scheduler stopped: an event handler prevented the " + view->name() + " view from shrinking.");
  }
}

static void
resume_started(core::View* started, core::View* active, uint64_t max_active, bool only_unfinished = false) {
  bool has_slot = has_download_slot();

  for (core::View::size_type i = 0; i < started->size_visible(); i++) {
    auto download = (started->begin_visible() + i)->get();

    if (download == nullptr || download->is_active())
      continue;

    if (only_unfinished && download->is_finished_with_selected())
      continue;

    if (!has_slot && !download->is_finished_with_selected())
      continue;

    auto lifetime = download->lifetime();
    auto size     = started->size_visible();

    control->core()->download_list()->resume(download);

    // A download that failed to start has left 'active' again, so count the view.
    if (active->size_visible() >= max_active)
      break;

    if (lifetime.expired() || started->size_visible() != size || (started->begin_visible() + i)->get() != download)
      throw torrent::input_error("Scheduler stopped: an event handler changed the started view.");

    has_slot = has_download_slot();
  }
}

torrent::Object
cmd_scheduler_simple_added(core::Download* download) {
  core::View* active     = *control->view_manager()->find("active");
  uint64_t    max_active = rpc::call_command_value("scheduler.max_active");

  if (active->size_visible() < max_active && (download->is_finished_with_selected() || has_download_slot()))
    control->core()->download_list()->resume(download);

  return torrent::Object();
}

// Finished downloads are left alone, as a free download slot is not what they are waiting for.
torrent::Object
cmd_scheduler_simple_finished() {
  if (rpc::call_command_value("scheduler.max_downloading") < 0)
    return torrent::Object();

  core::View* active     = *control->view_manager()->find("active");
  core::View* started    = *control->view_manager()->find("started");
  uint64_t    max_active = rpc::call_command_value("scheduler.max_active");

  if (active->size_visible() < max_active)
    resume_started(started, active, max_active, true);

  return torrent::Object();
}

torrent::Object
cmd_scheduler_simple_removed(core::Download* download) {
  control->core()->download_list()->pause(download);

  core::View* viewActive = *control->view_manager()->find("active");
  unsigned int numActive = viewActive->size_visible();
  int64_t maxActive = rpc::call_command("scheduler.max_active", torrent::Object()).as_value();

  // Without an active limit only 'scheduler.max_downloading' can hold a download back.
  if (maxActive < 0)
    return cmd_scheduler_simple_finished();

  if ((int64_t)numActive >= maxActive)
    return torrent::Object();

  // The 'started' view contains all the views we may choose amongst.
  core::View* viewStarted = *control->view_manager()->find("started");

  resume_started(viewStarted, viewActive, (uint64_t)maxActive);

  return torrent::Object();
}

torrent::Object
cmd_scheduler_simple_update() {
  core::View* viewActive = *control->view_manager()->find("active");
  core::View* viewStarted = *control->view_manager()->find("started");

  uint64_t maxActive       = rpc::call_command("scheduler.max_active", torrent::Object()).as_value();
  uint64_t max_downloading = rpc::call_command_value("scheduler.max_downloading");

  if (!has_download_slot())
    pause_excess(control->view_manager()->find_ptr_throw("scheduler_downloading"), max_downloading);

  if (viewActive->size_visible() < maxActive) {
    resume_started(viewStarted, viewActive, maxActive);

  } else {
    pause_excess(viewActive, maxActive);
  }

  return torrent::Object();
}

void
initialize_command_scheduler() {
  CMD2_VAR_VALUE("scheduler.max_active",      int64_t(-1));
  CMD2_VAR_VALUE("scheduler.max_downloading", int64_t(-1));

  CMD2_DL("scheduler.simple.added",    [](auto* download, auto) { return cmd_scheduler_simple_added(download); });
  CMD2_ANY("scheduler.simple.finished", [](auto, auto)          { return cmd_scheduler_simple_finished(); });
  CMD2_DL("scheduler.simple.removed",  [](auto* download, auto) { return cmd_scheduler_simple_removed(download); });
  CMD2_DL("scheduler.simple.update",   [](auto, auto)           { return cmd_scheduler_simple_update(); });
}
