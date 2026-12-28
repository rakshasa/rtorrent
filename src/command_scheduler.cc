#include "config.h"

#include <algorithm>
#include <sys/types.h>
#include <torrent/data/download_data.h>
#include <torrent/exceptions.h>

#include "core/manager.h"
#include "core/download.h"
#include "core/download_list.h"
#include "core/view.h"
#include "core/view_manager.h"

#include "globals.h"
#include "control.h"
#include "command_helpers.h"

// A download with every selected file done has nothing left to download, but is not complete.
static bool
is_unfinished(core::Download* download) {
  return download != nullptr && download->data()->is_not_partially_done() &&
    rpc::call_command_value("d.complete", rpc::make_target(download)) == 0;
}

static int64_t
count_unfinished(core::View* view) {
  return std::count_if(view->begin_visible(), view->end_visible(), [](auto& d) { return is_unfinished(d.get()); });
}

static bool
has_download_slot(core::View* active) {
  int64_t max_downloading = rpc::call_command_value("scheduler.max_downloading");

  return max_downloading < 0 || count_unfinished(active) < max_downloading;
}

static void
pause_active(core::View* active, core::Download* download) {
  auto size = active->size_visible();

  control->core()->download_list()->pause(download);

  if (active->size_visible() >= size)
    throw torrent::input_error("Scheduler stopped: an event handler prevented the active view from shrinking.");
}

static void
pause_excess_unfinished(core::View* active) {
  int64_t max_downloading = rpc::call_command_value("scheduler.max_downloading");

  if (max_downloading < 0)
    return;

  while (count_unfinished(active) > max_downloading) {
    auto itr = std::find_if(active->begin_visible(), active->end_visible(), [](auto& d) { return is_unfinished(d.get()); });

    pause_active(active, itr->get());
  }
}

static void
resume_started(core::View* started, core::View* active, uint64_t max_active, bool only_unfinished = false) {
  bool has_slot = has_download_slot(active);

  for (core::View::size_type i = 0; i < started->size_visible(); i++) {
    auto download = (started->begin_visible() + i)->get();

    if (download == nullptr || download->is_active())
      continue;

    if (!has_slot && is_unfinished(download))
      continue;

    if (only_unfinished && !is_unfinished(download))
      continue;

    auto lifetime = download->lifetime();
    auto size     = started->size_visible();

    control->core()->download_list()->resume(download);

    // A download that failed to start has left 'active' again, so count the view.
    if (active->size_visible() >= max_active)
      break;

    if (lifetime.expired() || started->size_visible() != size || (started->begin_visible() + i)->get() != download)
      throw torrent::input_error("Scheduler stopped: an event handler changed the started view.");

    has_slot = has_download_slot(active);
  }
}

torrent::Object
cmd_scheduler_simple_added(core::Download* download) {
  core::View* active     = *control->view_manager()->find("active");
  uint64_t    max_active = rpc::call_command_value("scheduler.max_active");

  if (active->size_visible() < max_active && (!is_unfinished(download) || has_download_slot(active)))
    control->core()->download_list()->resume(download);

  return torrent::Object();
}

// Finished downloads are left alone, as a free download slot is not what they are waiting for.
torrent::Object
cmd_scheduler_simple_finished([[maybe_unused]] core::Download* download) {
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
    return cmd_scheduler_simple_finished(download);

  if ((int64_t)numActive >= maxActive)
    return torrent::Object();

  // The 'started' view contains all the views we may choose amongst.
  core::View* viewStarted = *control->view_manager()->find("started");

  resume_started(viewStarted, viewActive, (uint64_t)maxActive);

  return torrent::Object();
}

torrent::Object
cmd_scheduler_simple_update([[maybe_unused]] core::Download* download) {
  core::View* viewActive = *control->view_manager()->find("active");
  core::View* viewStarted = *control->view_manager()->find("started");

  uint64_t maxActive = rpc::call_command("scheduler.max_active", torrent::Object()).as_value();

  pause_excess_unfinished(viewActive);

  if (viewActive->size_visible() < maxActive) {
    resume_started(viewStarted, viewActive, maxActive);

  } else {
    while (viewActive->size_visible() > maxActive)
      pause_active(viewActive, viewActive->begin_visible()->get());
  }

  return torrent::Object();
}

void
initialize_command_scheduler() {
  CMD2_VAR_VALUE("scheduler.max_active",      int64_t(-1));
  CMD2_VAR_VALUE("scheduler.max_downloading", int64_t(-1));

  CMD2_DL("scheduler.simple.added",    [](auto* download, auto) { return cmd_scheduler_simple_added(download); });
  CMD2_DL("scheduler.simple.finished", [](auto* download, auto) { return cmd_scheduler_simple_finished(download); });
  CMD2_DL("scheduler.simple.removed",  [](auto* download, auto) { return cmd_scheduler_simple_removed(download); });
  CMD2_DL("scheduler.simple.update",   [](auto* download, auto) { return cmd_scheduler_simple_update(download); });
}
