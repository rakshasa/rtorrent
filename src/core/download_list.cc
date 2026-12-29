#include "config.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <string_view>
#include <vector>
#include <torrent/data/file.h>
#include <torrent/utils/resume.h>
#include <torrent/exceptions.h>
#include <torrent/download/download.h>
#include <torrent/hash_string.h>
#include <torrent/object.h>
#include <torrent/object_stream.h>
#include <torrent/runtime/download_manager.h>
#include <torrent/runtime/runtime.h>
#include <torrent/utils/log.h>
#include <torrent/utils/string_manip.h>

#include "rpc/parse_commands.h"
#include "utils/functional.h"

#include "control.h"
#include "globals.h"
#include "manager.h"
#include "view.h"
#include "view_manager.h"

#include "core/dht_manager.h"
#include "core/download.h"
#include "core/download_list.h"
#include "session/session_manager.h"
#include "ui/root.h"

#define LT_LOG_DOWNLOAD_DEBUG(log_fmt, ...)                             \
  lt_log_print_hash(torrent::LOG_TORRENT_DEBUG, download->info()->hash(), "download_list : " log_fmt, __VA_ARGS__);
#define LT_LOG_DOWNLOAD_EVENTS(log_fmt, ...)                             \
  lt_log_print_info(torrent::LOG_TORRENT_EVENTS, download->info(), "download_list : " log_fmt, __VA_ARGS__);

#define DL_TRIGGER_EVENT(download, event_name)                          \
  rpc::commands.call_catch(event_name, rpc::make_target(download), torrent::Object(), "Event '" event_name "' failed: ");

namespace core {

// Set while resume() reports a failed start to the 'active' removal hooks.
static bool resume_failure_reporting = false;

// The 'scheduler_downloading' view holds the unfinished downloads in 'active', except those that failed
// to be hash checked.
static void
update_downloading(Download* download, const std::weak_ptr<void>& lifetime) {
  if (lifetime.expired())
    return;

  auto* active      = control->view_manager()->find_ptr_throw("active");
  auto* downloading = control->view_manager()->find_ptr_throw("scheduler_downloading");
  bool  in_active   = std::any_of(active->begin_visible(), active->end_visible(), [=](auto& d) { return d.get() == download; });

  if (in_active && !download->is_finished_with_selected() && !download->is_hash_failed())
    downloading->set_visible(download);
  else
    downloading->set_not_visible(download);
}

// This is not an event handler as those run before a finished download is resumed, and not at all
// after a handler that fails.
void
DownloadList::fill_download_slots(Download* download, const std::weak_ptr<void>& lifetime) {
  update_downloading(download, lifetime);

  if (!lifetime.expired())
    DL_TRIGGER_EVENT(download, "scheduler.simple.finished");
}

inline void
DownloadList::check_contains([[maybe_unused]] Download* d) {
#ifdef USE_EXTRA_DEBUG
  if (find(d->info()->hash()) == end())
    throw torrent::internal_error("DownloadList::check_contains(...) failed.");
#endif
}

void
DownloadList::clear() {
  m_clearing = true;
  utils::scope_guard guard([this]() { m_clearing = false; });

  int  error_count = 0;
  auto downloads   = std::vector<std::shared_ptr<Download>>(begin(), end());

  for (auto itr = downloads.rbegin(); itr != downloads.rend(); ++itr) {
    try {
      close(*itr);

    } catch (torrent::internal_error& e) {
      lt_log_print(torrent::LOG_ERRORS, "DownloadList::clear() failed to close download: %s", e.what());
      error_count++;
    }
  }

  while (!empty()) {
    auto download = base_type::pop_back();

    torrent::runtime::download_manager()->remove(*download->download());
  }

  if (error_count > 0)
    throw torrent::internal_error("DownloadList::clear() failed to close or remove " + std::to_string(error_count) + " downloads.");
}

void
DownloadList::session_save() {
  for (auto& download : *this)
    session_thread::manager()->save_resume_download(download.get());

  control->dht_manager()->save_dht_cache();
  control->ui()->save_input_history();
}

void
DownloadList::session_save_or_throw() {
  for (auto& download : *this)
    session_thread::manager()->save_resume_download_or_throw(download.get());

  control->dht_manager()->save_dht_cache();
  control->ui()->save_input_history();
}

size_t
DownloadListHash::operator()(const torrent::HashString& hash) const {
  return std::hash<std::string_view>{}(std::string_view(hash.data(), hash.size()));
}

size_t
DownloadListHash::operator()(const std::shared_ptr<Download>& download) const {
  return (*this)(download->info()->hash());
}

bool
DownloadListEqual::operator()(const torrent::HashString& hash, const std::shared_ptr<Download>& download) const {
  return hash == download->info()->hash();
}

bool
DownloadListEqual::operator()(const std::shared_ptr<Download>& download, const torrent::HashString& hash) const {
  return download->info()->hash() == hash;
}

bool
DownloadListEqual::operator()(const std::shared_ptr<Download>& lhs, const std::shared_ptr<Download>& rhs) const {
  return lhs->info()->hash() == rhs->info()->hash();
}

DownloadList::iterator
DownloadList::find(const torrent::HashString& hash) {
  return base_type::find(hash);
}

DownloadList::iterator
DownloadList::find_hex(const char* hash) {
  if (strlen(hash) != 40)
    return end();

  torrent::HashString key;

  if (torrent::utils::transform_from_hex(hash, hash + 40, key) != key.end())
    return end();

  return find(key);
}

Download*
DownloadList::find_hex_ptr(const char* hash) {
  iterator itr = find_hex(hash);

  return itr != end() ? itr->get() : NULL;
}

Download*
DownloadList::create(torrent::Object* obj, uint32_t tracker_key, bool printLog, bool is_session) {
  torrent::download::Download download;

  try {
    download = [&] {
      if (is_session)
        return torrent::runtime::download_manager()->add_session(std::unique_ptr<torrent::Object>(obj), tracker_key);

      return torrent::runtime::download_manager()->add_new(std::unique_ptr<torrent::Object>(obj), tracker_key);
    }();

  } catch (torrent::local_error& e) {
    if (printLog)
      lt_log_print(torrent::LOG_TORRENT_EVENTS, "download_list : could not create download : %s", e.what());

    return NULL;
  }

  // There's no non-critical exceptions that should be throwable by
  // the ctor, so don't catch.
  return new Download(download);
}

Download*
DownloadList::create(std::istream* str, uint32_t tracker_key, bool printLog, bool is_session) {
  auto object = std::make_unique<torrent::Object>();
  torrent::download::Download download;

  try {
    *str >> *object;

    // Don't throw input_error from here as gcc-3.3.5 produces bad
    // code.
    if (str->fail()) {
      if (printLog)
        lt_log_print(torrent::LOG_TORRENT_EVENTS, "download_list : could not create download : invalid or incomplete bencode data");

      return NULL;
    }

    download = [&] {
      if (is_session)
        return torrent::runtime::download_manager()->add_session(std::move(object), tracker_key);

      return torrent::runtime::download_manager()->add_new(std::move(object), tracker_key);
    }();

  } catch (torrent::local_error& e) {
    if (printLog)
      lt_log_print(torrent::LOG_TORRENT_EVENTS, "download_list : could not create download : %s", e.what());

    return NULL;
  }

  // There's no non-critical exceptions that should be throwable by
  // the ctor, so don't catch.
  return new Download(download);
}

// Event handlers must not add views while a download is inserted or erased,
// as the loops below iterate over the view manager.
static void
check_view_count(ViewManager::size_type count) {
  if (control->view_manager()->size() != count)
    throw torrent::internal_error("DownloadList: an event handler added a view while a download was inserted or erased.");
}

DownloadList::iterator
DownloadList::insert(Download* download) {
  if (!base_type::insert_back(std::shared_ptr<Download>(download)))
    throw torrent::internal_error("DownloadList::insert(...) info hash already in the list.");

  iterator itr      = find(download->info()->hash());
  auto     lifetime = download->lifetime();

  LT_LOG_DOWNLOAD_DEBUG("inserting download", 0);

  try {
    download->download()->on_open([download] {
        DL_TRIGGER_EVENT(download, "event.download.opened");
      });

    (*itr)->data()->slot_initial_hash()        = std::bind(&DownloadList::hash_done, this, download);
    (*itr)->data()->slot_download_done()       = std::bind(&DownloadList::received_finished, this, download);
    (*itr)->data()->slot_partially_done()      = [this, download] { fill_download_slots(download, download->lifetime()); };
    (*itr)->data()->slot_partially_restarted() = [download] { update_downloading(download, download->lifetime()); };

    // This needs to be separated into two different calls to ensure
    // the download remains in the view.
    for (auto v : *control->view_manager())
      v->insert(*itr);

    auto view_count = control->view_manager()->size();

    for (auto v : *control->view_manager()) {
      v->filter_download(download);
      check_view_count(view_count);

      // The filter events may erase the download.
      if (lifetime.expired())
        return end();
    }

    DL_TRIGGER_EVENT(*itr, "event.download.inserted");

    if (lifetime.expired())
      return end();

  } catch (torrent::local_error& e) {
    // Should perhaps relax this, just print an error and remove the
    // downloads?
    throw torrent::internal_error("Caught during DownloadList::insert(...): " + std::string(e.what()));
  }

  return itr;
}

void
DownloadList::erase_ptr(Download* download) {
  erase(find(download->info()->hash()));
}

DownloadList::iterator
DownloadList::erase(iterator itr) {
  View::check_unlocked();

  if (m_clearing)
    throw torrent::input_error("Cannot erase a download while the download list is being cleared.");

  if (itr == end())
    throw torrent::internal_error("DownloadList::erase(...) could not find download.");

  // An event handler below may erase the same download again.
  if ((*itr)->is_erasing())
    return std::next(itr);

  (*itr)->set_erasing();

  auto view_count = control->view_manager()->size();

  lt_log_print_hash(torrent::LOG_TORRENT_DEBUG, (*itr)->info()->hash(), "download_list : removing download");

  // Makes sure close doesn't restart hashing of this download.
  (*itr)->set_hash_failed(true);

  close(*itr);
  session_thread::manager()->remove_download(itr->get());

  DL_TRIGGER_EVENT(*itr, "event.download.erased");

  for (auto v : *control->view_manager()) {
    v->erase(itr->get());
    check_view_count(view_count);
  }

  auto download = *itr;
  auto next     = base_type::erase(itr);

  torrent::runtime::download_manager()->remove(*download->download());

  return next;
}

bool
DownloadList::open(Download* download) {
  try {

    open_throw(download);

    return true;

  } catch (torrent::local_error& e) {
    lt_log_print(torrent::LOG_TORRENT_EVENTS, "download_list : could not open download : %s", e.what());
    return false;
  }
}

void
DownloadList::open_throw(Download* download) {
  View::check_unlocked();
  check_contains(download);

  lt_log_print_hash(torrent::LOG_TORRENT_DEBUG, download->info()->hash(), "download_list : opening download");

  if (download->download()->info()->is_open())
    return;

  int openFlags = download->resume_flags();

  if (rpc::call_command_value("system.file.allocate"))
    openFlags |= torrent::runtime::download_open_enable_fallocate;

  download->download()->open(openFlags);
}

void
DownloadList::close(Download* download) {
  try {
    close_throw(download);

  } catch (torrent::local_error& e) {
    lt_log_print(torrent::LOG_TORRENT_EVENTS, "download_list : could not close download : %s", e.what());
  }
}

// Releases the files without changing the download's state, for callers that
// need the files closed and will keep using the download.
bool
DownloadList::close_files(Download* download) {
  View::check_unlocked();

  lt_log_print_hash(torrent::LOG_TORRENT_DEBUG, download->info()->hash(), "download_list : closing download files");

  auto lifetime = download->lifetime();

  if (download->download()->info()->is_active()) {
    download->download()->stop(torrent::runtime::download_stop_skip_tracker);

    if (lifetime.expired() || !download->download()->info()->is_open() || download->download()->info()->is_active())
      return false;

    if (torrent::resume_check_target_files(*download->download(), download->download()->bencode()->get_key("libtorrent_resume")))
      torrent::resume_save_progress(*download->download(), download->download()->bencode()->get_key("libtorrent_resume"));
  }

  if (download->download()->info()->is_open()) {
    download->download()->close();

    if (lifetime.expired() || download->download()->info()->is_open() || download->download()->info()->is_active())
      return false;
  }

  return !lifetime.expired();
}

void
DownloadList::close_directly(Download* download) {
  // set_state_stopped() would refuse only after the files are closed.
  View::check_unlocked();

  lt_log_print_hash(torrent::LOG_TORRENT_DEBUG, download->info()->hash(), "download_list : closing download directly");

  auto lifetime   = download->lifetime();
  bool was_active = download->download()->info()->is_active();
  bool was_open   = download->download()->info()->is_open();

  if (!close_files(download))
    return;

  set_state_stopped(download);

  if (lifetime.expired())
    return;

  if (was_active) {
    DL_TRIGGER_EVENT(download, "event.download.paused");

    if (lifetime.expired())
      return;

    update_paused_state(download);
  }

  if (was_open) {
    DL_TRIGGER_EVENT(download, "event.download.hash_removed");

    if (lifetime.expired())
      return;

    DL_TRIGGER_EVENT(download, "event.download.closed");
  }
}

void
DownloadList::set_state_stopped(Download* download) {
  auto lifetime = download->lifetime();

  control->view_manager()->find_ptr_throw("stopped")->set_visible(download);

  if (lifetime.expired())
    return;

  rpc::call_command("d.state.set", (int64_t)0, rpc::make_target(download));
}

void
DownloadList::update_paused_state(Download* download) {
  rpc::call_command("d.state_changed.set", torrent::this_thread::cached_seconds().count(), rpc::make_target(download));
  rpc::call_command("d.state_counter.set", rpc::call_command_value("d.state_counter", rpc::make_target(download)) + 1, rpc::make_target(download));

  // If initial seeding is complete, don't try it again when restarting.
  if (download->is_done() &&
      rpc::call_command("d.connection_current", torrent::Object(), rpc::make_target(download)).as_string() == "initial_seed")
    rpc::call_command("d.connection_seed.set", rpc::call_command("d.connection_current", torrent::Object(), rpc::make_target(download)), rpc::make_target(download));
}

void
DownloadList::close_quick(Download* download) {
  lt_log_print_hash(torrent::LOG_TORRENT_DEBUG, download->info()->hash(), "download_list : closing download quickly.");

  auto lifetime = download->lifetime();

  close(download);

  if (lifetime.expired() || download->download()->info()->is_open() || download->download()->info()->is_active())
    return;

  // Make sure we cancel any tracker requests. This should rather be
  // handled by some parameter to the close function, or some other
  // way of giving the client more control of when STOPPED requests
  // are sent.
  download->download()->manual_cancel();
}

void
DownloadList::close_throw(Download* download) {
  check_contains(download);

  LT_LOG_DOWNLOAD_DEBUG("closing download with throw", 0);

  // When pause gets called it will clear the initial hash check state
  // and set hash failed. This should ensure hashing doesn't restart
  // until resume gets called.
  auto lifetime = download->lifetime();

  pause(download);

  if (lifetime.expired())
    return;

  // Check for is_open after pause due to hashing.
  if (!download->is_open())
    return;

  // Save the torrent on close, this covers shutdown and if a torrent
  // is manually closed which would clear the progress data. For
  // better crash protection, save regulary in addition to this.
  //
  // Used to be in pause, but this was wrong for rehashing etc.
  //
  // Reconsider this save. Should be done explicitly when shutting down.
  //control->core()->download_store()->save(download);

  if (!close_files(download))
    return;

  if (!download->is_hash_failed() && rpc::call_command_value("d.hashing", rpc::make_target(download)) != Download::variable_hashing_stopped)
    throw torrent::internal_error("DownloadList::close_throw(...) called but we're going into a hashing loop.");

  DL_TRIGGER_EVENT(download, "event.download.hash_removed");

  if (lifetime.expired())
    return;

  DL_TRIGGER_EVENT(download, "event.download.closed");
}

void
DownloadList::close_keep_hash_queue(Download* download) {
  if (!download->is_hash_checking() && !download->is_hash_failed() &&
      rpc::call_command_value("d.state", rpc::make_target(download)) == 1 &&
      rpc::call_command_value("d.hashing", rpc::make_target(download)) != Download::variable_hashing_stopped) {
    bool was_open = download->is_open();

    if (!close_files(download))
      return;

    if (was_open)
      DL_TRIGGER_EVENT(download, "event.download.closed");

    return;
  }

  close_throw(download);
}

void
DownloadList::resume(Download* download, int flags) {
  // Refuse before the catch below hides the refusal of the view change.
  View::check_unlocked();
  check_contains(download);

  if (download->is_hash_failed())
    return;

  // A removal hook that resumes again would repeat the failed start without end.
  if (resume_failure_reporting)
    throw torrent::input_error("Cannot resume a download while a failed start is reported.");

  LT_LOG_DOWNLOAD_DEBUG("resuming download : flags:%0x.", flags);

  constexpr auto resume_failed_message = "Could not resume download: ";

  auto           lifetime = download->lifetime();

  try {

    if (download->download()->info()->is_active())
      return;

    rpc::parse_command_single(rpc::make_target(download), "view.set_visible=active");
    update_downloading(download, lifetime);

    if (lifetime.expired())
      return;

    // We need to make sure the flags aren't reset if someone decideds
    // to call resume() while it is hashing, etc.
    if (download->resume_flags() == Download::default_resume_flags)
      download->set_resume_flags(flags);

    // Manual or end-of-download rehashing clears the resume data so
    // we can just start the hashing again without clearing it again.
    //
    // It is also assumed the is_hash_checked flag gets cleared when
    // 'hashing' was set.
    if (!download->is_hash_checked()) {
      if (rpc::call_command_value("d.hashing", rpc::make_target(download)) == Download::variable_hashing_stopped)
        rpc::call_command("d.hashing.set", Download::variable_hashing_initial, rpc::make_target(download));

      DL_TRIGGER_EVENT(download, "event.download.hash_queued");
      return;
    }

    // This will never actually do anything due to the above hash check.
    // open_throw(download);

    auto cached_seconds = torrent::this_thread::cached_seconds().count();

    rpc::call_command("d.state_changed.set", cached_seconds, rpc::make_target(download));
    rpc::call_command("d.state_counter.set", rpc::call_command_value("d.state_counter", rpc::make_target(download)) + 1, rpc::make_target(download));

    if (download->is_done()) {
      torrent::Object conn_current = rpc::call_command("d.connection_seed", torrent::Object(), rpc::make_target(download));
      torrent::Object choke_up     = rpc::call_command("d.up.choke_heuristics.seed", torrent::Object(), rpc::make_target(download));
      torrent::Object choke_down   = rpc::call_command("d.down.choke_heuristics.seed", torrent::Object(), rpc::make_target(download));

      if (conn_current.is_string_empty()) conn_current = rpc::call_command("protocol.connection.seed", torrent::Object(), rpc::make_target(download));
      if (choke_up.is_string_empty())     choke_up     = rpc::call_command("protocol.choke_heuristics.up.seed", torrent::Object(), rpc::make_target(download));
      if (choke_down.is_string_empty())   choke_down   = rpc::call_command("protocol.choke_heuristics.down.seed", torrent::Object(), rpc::make_target(download));

      rpc::call_command("d.connection_current.set",    conn_current, rpc::make_target(download));
      rpc::call_command("d.up.choke_heuristics.set",   choke_up, rpc::make_target(download));
      rpc::call_command("d.down.choke_heuristics.set", choke_down, rpc::make_target(download));

    } else {
      torrent::Object conn_current = rpc::call_command("d.connection_leech", torrent::Object(), rpc::make_target(download));
      torrent::Object choke_up     = rpc::call_command("d.up.choke_heuristics.leech", torrent::Object(), rpc::make_target(download));
      torrent::Object choke_down   = rpc::call_command("d.down.choke_heuristics.leech", torrent::Object(), rpc::make_target(download));

      if (conn_current.is_string_empty()) conn_current = rpc::call_command("protocol.connection.leech", torrent::Object(), rpc::make_target(download));
      if (choke_up.is_string_empty())     choke_up     = rpc::call_command("protocol.choke_heuristics.up.leech", torrent::Object(), rpc::make_target(download));
      if (choke_down.is_string_empty())   choke_down   = rpc::call_command("protocol.choke_heuristics.down.leech", torrent::Object(), rpc::make_target(download));

      rpc::call_command("d.connection_current.set",    conn_current, rpc::make_target(download));
      rpc::call_command("d.up.choke_heuristics.set",   choke_up, rpc::make_target(download));
      rpc::call_command("d.down.choke_heuristics.set", choke_down, rpc::make_target(download));

      // For the moment, clear the resume data so we force hash-check
      // on non-complete downloads after a crash. This shouldn't be
      // needed, but for some reason linux 2.6 is very lazy about
      // updating mtime.
      //
      // Disabling this due to the new resume code.
      //      torrent::resume_save_progress(*download->download(), download->download()->bencode()->get_key("libtorrent_resume"), true);
    }

    // If the DHT server is set to auto, start it now.
    if (!download->download()->info()->is_private())
      control->dht_manager()->auto_start();

    // Update the priority to ensure it has the correct
    // seeding/unfinished modifiers.
    download->set_priority(download->priority());
    download->download()->start(download->resume_flags());

    // A start that works retires the failure an earlier resume reported.
    if (download->message().starts_with(resume_failed_message))
      download->set_message("");

    download->set_resume_flags(Download::default_resume_flags);

    DL_TRIGGER_EVENT(download, "event.download.resumed");

  } catch (torrent::local_error& e) {
    if (lifetime.expired()) {
      lt_log_print(torrent::LOG_TORRENT_EVENTS, "download_list : could not resume download : %s", e.what());
      return;
    }

    LT_LOG_DOWNLOAD_EVENTS("could not resume download : %s", e.what());

    // The download did not start: report why and give up its slot in the 'active' view,
    // which the scheduler counts. The state stays as the user set it.
    download->set_message(resume_failed_message + std::string(e.what()));

    resume_failure_reporting = true;
    utils::scope_guard guard([]() { resume_failure_reporting = false; });

    control->view_manager()->find_ptr_throw("active")->set_not_visible(download);
    update_downloading(download, lifetime);
  }
}

void
DownloadList::pause(Download* download, int flags) {
  // Refuse before the catch below hides the refusal of the view change.
  View::check_unlocked();
  check_contains(download);

  LT_LOG_DOWNLOAD_DEBUG("pausing download : flags:%0x.", flags);

  auto lifetime = download->lifetime();

  try {

    download->set_resume_flags(Download::default_resume_flags);

    // Free the download slot first, as a handler on the 'active' view may start another download.
    control->view_manager()->find_ptr_throw("scheduler_downloading")->set_not_visible(download);

    if (lifetime.expired())
      return;

    rpc::parse_command_single(rpc::make_target(download), "view.set_not_visible=active");
    update_downloading(download, lifetime);

    if (lifetime.expired())
      return;

    // Always clear hashing on pause. When a hashing request is added,
    // it should have cleared the hash resume data.
    if (rpc::call_command_value("d.hashing", rpc::make_target(download)) != Download::variable_hashing_stopped) {
      download->download()->hash_stop();
      rpc::call_command_set_value("d.hashing.set", Download::variable_hashing_stopped, rpc::make_target(download));

      DL_TRIGGER_EVENT(download, "event.download.hash_removed");

      if (lifetime.expired())
        return;
    }

    if (!download->download()->info()->is_active())
      return;

    download->download()->stop(flags);
    torrent::resume_save_progress(*download->download(), download->download()->bencode()->get_key("libtorrent_resume"));

    // TODO: This is actually for pause, not stop... And doesn't get
    // called when the download isn't active, but was in the 'started'
    // view.
    DL_TRIGGER_EVENT(download, "event.download.paused");

    if (lifetime.expired())
      return;

    update_paused_state(download);

    // Save the state after all the slots, etc have been called so we
    // include the modifications they may make.
    //control->core()->download_store()->save(download);

  } catch (torrent::local_error& e) {
    if (lifetime.expired()) {
      lt_log_print(torrent::LOG_TORRENT_EVENTS, "download_list : could not pause download : %s", e.what());
      return;
    }

    LT_LOG_DOWNLOAD_EVENTS("could not pause download : %s", e.what());
  }
}

void
DownloadList::check_hash(Download* download) {
  // hash_queue() clears the progress of a closed download before any view change.
  View::check_unlocked();
  check_contains(download);

  LT_LOG_DOWNLOAD_DEBUG("checking hash", 0);

  auto lifetime = download->lifetime();

  try {
    if (rpc::call_command_value("d.hashing", rpc::make_target(download)) != Download::variable_hashing_stopped)
      return;

    hash_queue(download, Download::variable_hashing_rehash);

  } catch (torrent::local_error& e) {
    if (lifetime.expired()) {
      lt_log_print(torrent::LOG_TORRENT_EVENTS, "download_list : could not check hash : %s", e.what());
      return;
    }

    LT_LOG_DOWNLOAD_EVENTS("could not check hash : %s", e.what());
  }
}

void
DownloadList::hash_done(Download* download) {
  check_contains(download);

  LT_LOG_DOWNLOAD_DEBUG("hash done", 0);

  if (download->is_hash_checking() || download->is_active())
    throw torrent::internal_error("DownloadList::hash_done(...) download in invalid state.");

  if (!download->is_hash_checked()) {
    download->set_hash_failed(true);

    auto& msg = download->download()->hash_error_message();
    if (!msg.empty())
      download->set_message(msg);

    auto lifetime = download->lifetime();

    // Free the download slot first, as in pause().
    update_downloading(download, lifetime);
    control->view_manager()->find_ptr_throw("active")->set_not_visible(download);

    if (lifetime.expired())
      return;

    DL_TRIGGER_EVENT(download, "event.download.hash_failed");
    fill_download_slots(download, lifetime);
    return;
  }

  // Need to find some sane conditional here. Can we check the total
  // downloaded to ensure something was transferred, thus we didn't
  // just hash an already completed torrent with lacking session data?
  //
  // Perhaps we should use a seperate variable or state, and check
  // that. Thus we can bork the download if the hash check doesn't
  // confirm all the data, avoiding large BW usage on f.ex. the
  // ReiserFS bug with >4GB files.

  int64_t hashing = rpc::call_command_value("d.hashing", rpc::make_target(download));
  rpc::call_command_set_value("d.hashing.set", Download::variable_hashing_stopped, rpc::make_target(download));

  if (download->is_done() && download->download()->info()->is_meta_download())
    return process_meta_download(download);

  constexpr auto completed_unfinished_message =
    "Download registered as completed, but hash check returned unfinished chunks.";
  constexpr auto final_bad_chunks_message = "Hash check on download completion found bad chunks.";
  constexpr auto invalid_hashing_message =
    "Hash check completed but the \"hashing\" variable is in an invalid state.";

  // A pass that found every chunk retires the diagnoses an earlier pass set
  // below. Any other message is left alone.
  if (download->is_done() &&
      (hashing == Download::variable_hashing_initial ||
       hashing == Download::variable_hashing_rehash ||
       hashing == Download::variable_hashing_last) &&
      (download->message() == completed_unfinished_message ||
       download->message() == final_bad_chunks_message ||
       download->message() == invalid_hashing_message))
    download->set_message("");

  switch (hashing) {
  case Download::variable_hashing_initial:
  case Download::variable_hashing_rehash:
    // Normal re/hashing.

    // If the download was previously completed but the files were
    // f.ex deleted, then we clear the state and complete.
    if (rpc::call_command_value("d.complete", rpc::make_target(download)) && !download->is_done()) {
      auto lifetime = download->lifetime();

      set_state_stopped(download);

      if (lifetime.expired())
        return;

      download->set_message(completed_unfinished_message);
    }

    // Save resume data so we update time-stamps and priorities if
    // they were invalid/changed while loading/hashing.
    rpc::call_command("d.complete.set", (int64_t)download->is_done(), rpc::make_target(download));
    torrent::resume_save_progress(*download->download(), download->download()->bencode()->get_key("libtorrent_resume"));

    if (rpc::call_command_value("d.state", rpc::make_target(download)) == 1) {
      auto lifetime = download->lifetime();

      resume(download, download->resume_flags());

      if (lifetime.expired())
        return;
    }

    break;

  case Download::variable_hashing_last:

    if (download->is_done()) {
      confirm_finished(download);
    } else {
      download->set_message(final_bad_chunks_message);
      LT_LOG_DOWNLOAD_EVENTS("hash check on download completion found bad chunks", 0);

      DL_TRIGGER_EVENT(download, "event.download.hash_final_failed");
    }

    // TODO: Should we skip the 'hash_done' event here?
    return;

  case Download::variable_hashing_stopped:
  default:
    // Either an error or someone wrote to the hashing variable...
    download->set_message(invalid_hashing_message);
    return;
  }

  auto lifetime = download->lifetime();

  DL_TRIGGER_EVENT(download, "event.download.hash_done");
  fill_download_slots(download, lifetime);
}

void
DownloadList::hash_queue(Download* download, int type) {
  check_contains(download);

  LT_LOG_DOWNLOAD_DEBUG("hash queue : type:%d", type);

  if (rpc::call_command_value("d.hashing", rpc::make_target(download)) != Download::variable_hashing_stopped)
    throw torrent::internal_error("DownloadList::hash_queue(...) hashing already queued.");

  // HACK
  if (download->is_open()) {
    auto lifetime = download->lifetime();

    pause(download, torrent::runtime::download_stop_skip_tracker);

    if (lifetime.expired())
      return;

    download->download()->close();

    DL_TRIGGER_EVENT(download, "event.download.hash_removed");

    if (lifetime.expired())
      return;

    DL_TRIGGER_EVENT(download, "event.download.closed");

    if (lifetime.expired())
      return;
  }

  torrent::resume_clear_progress(*download->download(), download->download()->bencode()->get_key("libtorrent_resume"));

  download->set_hash_failed(false);
  rpc::call_command_set_value("d.hashing.set", type, rpc::make_target(download));

  if (download->is_open())
    throw torrent::internal_error("DownloadList::hash_clear(...) download still open.");

  // If any more stuff is added here, make sure resume etc are still
  // correct.
  DL_TRIGGER_EVENT(download, "event.download.hash_queued");
}

void
DownloadList::received_finished(Download* download) {
  check_contains(download);

  LT_LOG_DOWNLOAD_DEBUG("received finished", 0);

  if (rpc::call_command_value("pieces.hash.on_completion"))
    // Set some 'checking_finished_thingie' variable to make hash_done
    // trigger correctly, also so it can bork on missing data.
    hash_queue(download, Download::variable_hashing_last);
  else
    confirm_finished(download);
}

// The download must be open when we call this function.
void
DownloadList::confirm_finished(Download* download) {
  check_contains(download);

  LT_LOG_DOWNLOAD_DEBUG("confirming finished", 0);

  if (download->download()->info()->is_meta_download())
    return process_meta_download(download);

  rpc::call_command("d.complete.set", (int64_t)1, rpc::make_target(download));

  // Clean up these settings:
  torrent::Object conn_current = rpc::call_command("d.connection_seed", torrent::Object(), rpc::make_target(download));
  torrent::Object choke_up     = rpc::call_command("d.up.choke_heuristics.seed", torrent::Object(), rpc::make_target(download));
  torrent::Object choke_down   = rpc::call_command("d.down.choke_heuristics.seed", torrent::Object(), rpc::make_target(download));

  if (conn_current.is_string_empty()) conn_current = rpc::call_command("protocol.connection.seed", torrent::Object(), rpc::make_target(download));
  if (choke_up.is_string_empty())     choke_up     = rpc::call_command("protocol.choke_heuristics.up.seed", torrent::Object(), rpc::make_target(download));
  if (choke_down.is_string_empty())   choke_down   = rpc::call_command("protocol.choke_heuristics.down.seed", torrent::Object(), rpc::make_target(download));

  // libtorrent refuses initial seeding on an active download.
  if (download->is_active() && conn_current.as_string() == "initial_seed")
    conn_current = "seed";

  rpc::call_command("d.connection_current.set",    conn_current, rpc::make_target(download));
  rpc::call_command("d.up.choke_heuristics.set",   choke_up, rpc::make_target(download));
  rpc::call_command("d.down.choke_heuristics.set", choke_down, rpc::make_target(download));

  download->set_priority(download->priority());

  if (rpc::call_command_value("d.peers_min", rpc::make_target(download)) == rpc::call_command_value("throttle.min_peers.normal") &&
      rpc::call_command_value("throttle.min_peers.seed") >= 0)
    rpc::call_command("d.peers_min.set", rpc::call_command("throttle.min_peers.seed"), rpc::make_target(download));

  if (rpc::call_command_value("d.peers_max", rpc::make_target(download)) == rpc::call_command_value("throttle.max_peers.normal") &&
      rpc::call_command_value("throttle.max_peers.seed") >= 0)
    rpc::call_command("d.peers_max.set", rpc::call_command("throttle.max_peers.seed"), rpc::make_target(download));

  // Do this before the slots are called in case one of them closes
  // the download.
  //
  // Obsolete.
  if (!download->is_active() && rpc::call_command_value("session.on_completion") != 0)
    session_thread::manager()->save_resume_download(download);

  // Send the completed request before resuming so we don't reset the
  // up/downloaded baseline.
  download->download()->send_completed();

  // The finished event may erase the download.
  auto lifetime = download->lifetime();

  DL_TRIGGER_EVENT(download, "event.download.finished");

  if (lifetime.expired())
    return;

//   if (download->resume_flags() != Download::default_resume_flags)
//     throw torrent::internal_error("DownloadList::confirm_finished(...) download->resume_flags() != Download::default_resume_flags.");

  // See #1292.
  //
  // Just reset the value for the moment. If a torrent finishes while
  // others are hashing, or some other situtation that causes resume
  // flag to change could cause the state to be invalid.
  //
  // TODO: Add a check when setting the flags to see if the torrent is
  // being hashed.
  download->set_resume_flags(Download::default_resume_flags);

  if (!download->is_active() && rpc::call_command_value("d.state", rpc::make_target(download)) == 1)
    resume(download,
           torrent::runtime::download_start_no_create |
           torrent::runtime::download_start_skip_tracker |
           torrent::runtime::download_start_keep_baseline);

  fill_download_slots(download, lifetime);
}

void
DownloadList::process_meta_download(Download* download) {
  LT_LOG_DOWNLOAD_DEBUG("processing meta download", 0);

  auto lifetime = download->lifetime();

  rpc::call_command("d.stop", torrent::Object(), rpc::make_target(download));

  if (lifetime.expired())
    return;

  rpc::call_command("d.close", torrent::Object(), rpc::make_target(download));

  if (lifetime.expired())
    return;

  std::string  metafile = (*download->file_list()->begin())->frozen_path().str();

  std::fstream file(metafile.c_str(), std::ios::in | std::ios::binary);

  if (!file.is_open()) {
    LT_LOG_DOWNLOAD_EVENTS("could not read download metadata : %s", metafile.c_str());
    return;
  }

  auto bencode = std::make_unique<torrent::Object>(torrent::Object::create_map());
  file >> bencode->insert_key("info", torrent::Object());

  if (file.fail()) {
    LT_LOG_DOWNLOAD_EVENTS("could not create download, the input is not a valid torrent : %s", metafile.c_str());
    return;
  }

  file.close();

  // Steal the keys we still need. The old download has no use for them.
  bencode->insert_key("rtorrent_meta_download", torrent::Object()).swap(download->bencode()->get_key("rtorrent_meta_download"));

  if (download->bencode()->has_key("announce"))
    bencode->insert_key("announce", torrent::Object()).swap(download->bencode()->get_key("announce"));

  if (download->bencode()->has_key("announce-list"))
    bencode->insert_key("announce-list", torrent::Object()).swap(download->bencode()->get_key("announce-list"));

  erase_ptr(download);

  control->core()->try_create_download_from_meta_download(std::move(bencode), metafile);
}

}
