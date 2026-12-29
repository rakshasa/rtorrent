#include "config.h"

#include <algorithm>
#include <functional>
#include <iterator>
#include <torrent/download/download.h>
#include <torrent/exceptions.h>
#include <torrent/system/callbacks.h>

#include "control.h"
#include "download.h"
#include "download_list.h"
#include "manager.h"
#include "rpc/object_storage.h"
#include "rpc/parse_commands.h"
#include "view.h"

namespace core {

// Also add focus thingie here?
// Matches the list entry that owns a given download.
inline auto
entry_is(Download* download) {
  return [download](const std::shared_ptr<Download>& entry) { return entry.get() == download; };
}

// Held while a filter or sort command runs, see View::check_unlocked().
static unsigned int view_lock_count = 0;

struct view_lock {
  view_lock() { view_lock_count++; }
  ~view_lock() { view_lock_count--; }
};

struct view_downloads_compare {
  view_downloads_compare(const torrent::Object& cmd) :
      m_command(cmd) {}

  bool operator()(const std::shared_ptr<Download>& d1, const std::shared_ptr<Download>& d2) const {
    return (*this)(d1.get(), d2.get());
  }

  bool operator()(Download* d1, Download* d2) const {
    try {
      if (m_command.is_empty())
        return false;

      view_lock lock;

      if (!m_command.is_dict_key())
        return rpc::parse_command_single(rpc::make_target_pair(d1, d2), m_command.as_string()).as_value();

      // torrent::Object tmp_command = m_command;

      // uint32_t flags = tmp_command.flags() & torrent::Object::mask_function;
      // tmp_command.unset_flags(torrent::Object::mask_function);
      // tmp_command.set_flags((flags >> 1) & torrent::Object::mask_function);

      // rpc::parse_command_execute(rpc::make_target_pair(d1, d2), &tmp_command);
      // return rpc::commands.call_command(tmp_command.as_dict_key().c_str(), tmp_command.as_dict_obj(),
      //                                   rpc::make_target_pair(d1, d2)).as_value();

      return rpc::commands.call_command(m_command.as_dict_key().c_str(), m_command.as_dict_obj(), rpc::make_target_pair(d1, d2)).as_value();

    } catch (torrent::input_error& e) {
      control->core()->push_log(e.what());

      return false;
    }
  }

  const torrent::Object& m_command;
};

struct view_downloads_filter {
  view_downloads_filter(const torrent::Object& cmd, const torrent::Object& cmd2) :
      m_command(cmd), m_command2(cmd2) {}

  bool operator()(const std::shared_ptr<Download>& d1) const {
    return (*this)(d1.get());
  }

  bool operator()(Download* d1) const {
    return this->evalCmd(m_command, d1) && this->evalCmd(m_command2, d1);
  }

  bool evalCmd(const torrent::Object& cmd, Download* d1) const {
    if (cmd.is_empty())
      return true;

    try {
      view_lock lock;
      torrent::Object result;

      if (cmd.is_dict_key()) {
        // torrent::Object tmp_command = cmd;

        // uint32_t flags = tmp_command.flags() & torrent::Object::mask_function;
        // tmp_command.unset_flags(torrent::Object::mask_function);
        // tmp_command.set_flags((flags >> 1) & torrent::Object::mask_function);

        // rpc::parse_command_execute(rpc::make_target(d1), &tmp_command);
        // result = rpc::commands.call_command(tmp_command.as_dict_key().c_str(), tmp_command.as_dict_obj(),
        //                                     rpc::make_target(d1));

        result = rpc::commands.call_command(cmd.as_dict_key().c_str(), cmd.as_dict_obj(), rpc::make_target(d1));

      } else {
        result = rpc::parse_command_single(rpc::make_target(d1), cmd.as_string());
      }

      switch (result.type()) {
        //      case torrent::Object::TYPE_RAW_BENCODE: return !result.as_raw_bencode().empty();
      case torrent::Object::TYPE_VALUE:
        return result.as_value();
      case torrent::Object::TYPE_STRING:
        return !result.as_string().empty();
      case torrent::Object::TYPE_LIST:
        return !result.as_list().empty();
      case torrent::Object::TYPE_MAP:
        return !result.as_map().empty();
      default:
        return false;
      }

      // The default filter action is to return true, to not filter
      // the download out.
      return true;

    } catch (torrent::input_error& e) {
      control->core()->push_log(e.what());

      return false;
    }
  }

  const torrent::Object& m_command;
  const torrent::Object& m_command2;
};

void
View::check_unlocked() {
  if (view_lock_count != 0)
    throw torrent::input_error("View filter and sort commands cannot change views or downloads.");
}

void
View::emit_changed() {
  torrent::main_thread::ensure_callback(m_callback_changed, [this] { emit_changed_now(); });
}

void
View::emit_changed_now() {
  for (auto& itr : m_signal_changed)
    itr();
}

View::~View() {
  torrent::main_thread::cancel_callback(m_callback_changed);

  if (m_name.empty())
    return;

  clear_filter_on();
}

void
View::initialize(const std::string& name) {
  if (!m_name.empty())
    throw torrent::internal_error("View::initialize(...) called on an already initialized view.");

  if (name.empty())
    throw torrent::internal_error("View::initialize(...) called with an empty name.");

  m_name = name;

  // Urgh, wrong. No filtering being done.
  for (const auto& d : *control->core()->download_list())
    push_back(d);

  m_size  = base_type::size();
  m_focus = 0;
}

void
View::erase(Download* download) {
  iterator itr = std::find_if(base_type::begin(), base_type::end(), entry_is(download));

  if (itr >= end_visible()) {
    erase_internal(itr);

  } else {
    erase_internal(itr);
    rpc::call_object_nothrow(m_event_removed, rpc::make_target(download));
  }
}

void
View::set_visible(Download* download) {
  check_unlocked();

  iterator itr = std::find_if(begin_filtered(), end_filtered(), entry_is(download));

  if (itr == end_filtered())
    return;

  // Don't optimize erase since we want to keep the order of the
  // non-visible elements.
  auto entry = *itr;

  base_type::erase(itr);
  insert_visible(entry);

  rpc::call_object_nothrow(m_event_added, rpc::make_target(download));
}

void
View::set_not_visible(Download* download) {
  check_unlocked();

  iterator itr = std::find_if(begin_visible(), end_visible(), entry_is(download));

  if (itr == end_visible())
    return;

  m_size--;
  m_focus -= (m_focus > position(itr));

  // Don't optimize erase since we want to keep the order of the
  // non-visible elements.
  auto entry = *itr;

  base_type::erase(itr);
  base_type::push_back(entry);

  rpc::call_object_nothrow(m_event_removed, rpc::make_target(download));
}

void
View::next_focus(unsigned int i) {
  if (empty_visible())
    return;

  // If at the boundary, roll over
  if (m_focus == size() - 1) {
    m_focus = size();
    emit_changed();
    return;
  }

  // Move forward, stop at the boundary
  if (m_focus == size()) // Needs special handling to ensure it's not off by one
    m_focus = i - 1;
  else
    m_focus += i;
  if (m_focus > size() - 1)
    m_focus = size() - 1;

  emit_changed();
}

void
View::prev_focus(unsigned int i) {
  if (empty_visible())
    return;

  // If at the boundary, roll over
  if (m_focus == size()) {
    m_focus = size() - 1;
    emit_changed();
    return;
  }

  // Move backward, stop at the boundary
  m_focus -= i;
  if (m_focus < 0 || m_focus > size())
    m_focus = size();

  emit_changed();
}

void
View::sort_by(const torrent::Object& command) {
  check_unlocked();

  if (m_sorting_disabled || size_visible() < 2 || command.is_empty())
    return;

  Download* curFocus = focus() != end_visible() ? focus()->get() : NULL;

  // Don't go randomly switching around equivalent elements.
  std::stable_sort(begin(), end_visible(), view_downloads_compare(command));

  m_focus = position(std::find_if(begin(), end_visible(), entry_is(curFocus)));
  emit_changed();
}

void
View::filter() {
  check_unlocked();

  // Do NOT allow filter STARTED, STOPPED and SCHEDULER_DOWNLOADING views: they are special
  if (m_name == "started" || m_name == "stopped" || m_name == "scheduler_downloading")
    return;

  // Parition the list in two steps so we know which elements changed.
  iterator  splitVisible  = std::stable_partition(begin_visible(), end_visible(), view_downloads_filter(m_filter, m_temp_filter));
  iterator  splitFiltered = std::stable_partition(begin_filtered(), end_filtered(), view_downloads_filter(m_filter, m_temp_filter));

  base_type changed(splitVisible, splitFiltered);
  iterator  splitChanged = changed.begin() + std::distance(splitVisible, end_visible());

  m_size = std::distance(begin(), std::copy(splitChanged, changed.end(), splitVisible));
  std::copy(changed.begin(), splitChanged, begin_filtered());

  // Fix this...
  m_focus = std::min(m_focus, m_size);

  // The events run on the 'changed' copy after the filter commands, so
  // they may change views. Skip downloads an earlier event erased.
  if (!m_event_removed.is_empty())
    std::for_each(changed.begin(), splitChanged, [this](const auto& d) {
        if (!d->lifetime().expired())
          rpc::call_object_d_nothrow(m_event_removed, d.get());
      });

  if (!m_event_added.is_empty())
    std::for_each(splitChanged, changed.end(), [this](const auto& d) {
        if (!d->lifetime().expired())
          rpc::call_object_d_nothrow(m_event_added, d.get());
      });

  emit_changed();
}

void
View::filter_by(const torrent::Object& condition, View::base_type& result) {
  // std::copy_if(begin_visible(), end_visible(), result.begin(), view_downloads_filter(condition));
  view_downloads_filter matches = view_downloads_filter(condition, m_temp_filter);

  for (iterator itr = begin_visible(); itr != end_visible(); ++itr)
    if (*itr != nullptr && matches(itr->get()))
      result.push_back(*itr);
}

void
View::filter_download(core::Download* download) {
  check_unlocked();

  auto itr = [&] {
      if (!base_type::empty() && base_type::back().get() == download)
        return std::prev(base_type::end());

      return std::find_if(base_type::begin(), base_type::end(), entry_is(download));
    }();

  if (itr == base_type::end())
    throw torrent::internal_error("View::filter_download(...) could not find download.");

  if (view_downloads_filter(m_filter, m_temp_filter)(download)) {
    if (itr >= end_visible()) {
      auto entry = *itr;

      erase_internal(itr);
      insert_visible(entry);

      rpc::call_object_nothrow(m_event_added, rpc::make_target(download));

    } else {
      // This makes sure the download is sorted even if it is
      // already visible.
      //
      // Consider removing this.
      auto entry = *itr;

      erase_internal(itr);
      insert_visible(entry);
    }

  } else {
    if (itr >= end_visible())
      return;

    auto entry = *itr;

    erase_internal(itr);
    base_type::push_back(entry);

    rpc::call_object_nothrow(m_event_removed, rpc::make_target(download));
  }

  emit_changed();
}

void
View::set_filter_on_event(const std::string& event) {
  control->object_storage()->set_str_multi_key(event, "!view." + m_name, "view.filter_download=" + m_name);
}

void
View::clear_filter_on() {
  control->object_storage()->rlookup_clear("!view." + m_name);
}

inline void
View::insert_visible(const std::shared_ptr<Download>& d) {
  auto itr = end_visible();

  if (!m_sorting_disabled && !m_sortNew.is_empty())
    itr = std::find_if(begin_visible(), end_visible(), [this, &d](const auto& d2) { return view_downloads_compare(m_sortNew)(d, d2); });

  m_size++;
  m_focus += (m_focus >= position(itr));

  base_type::insert(itr, d);
}

inline void
View::erase_internal(iterator itr) {
  if (itr == end_filtered())
    throw torrent::internal_error("View::erase_visible(...) iterator out of range.");

  m_size -= (itr < end_visible());
  m_focus -= (m_focus > position(itr));

  base_type::erase(itr);
}

} // namespace core
