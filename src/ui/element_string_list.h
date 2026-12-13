#ifndef RTORRENT_UI_ELEMENT_STRING_LIST_H
#define RTORRENT_UI_ELEMENT_STRING_LIST_H

#include <list>
#include <string>
#include <algorithm>
#include <functional>
#include <torrent/utils/log.h>

#include "element_base.h"

#include "display/window_string_list.h"

class Control;

namespace ui {

class ElementStringList : public ElementBase {
public:
  typedef display::WindowStringList     WStringList;
  typedef std::list<std::string>        List;

  void                activate(display::Frame* frame, bool focus = true);
  void                disable();

  display::Window*    window() { return m_window; }

  template <typename InputIter>
  void                set_range(InputIter first, InputIter last) {
    m_list.clear();

    while (first != last)
      m_list.push_back(*(first++));

    if (m_window != NULL) {
      lt_log_print(torrent::LOG_UI_EVENTS, "element_string_list: set range (visible)");

      m_window->set_range(m_list.begin(), m_list.end());
      m_window->mark_dirty();
    } else {
      lt_log_print(torrent::LOG_UI_EVENTS, "element_string_list: set range (hidden)");
    }
  }

  // A hack, clean this up.
  template <typename InputIter>
  void                set_range_dirent(InputIter first, InputIter last) {
    m_list.clear();

    while (first != last)
      m_list.push_back((first++)->s_name);

    if (m_window != NULL) {
      lt_log_print(torrent::LOG_UI_EVENTS, "element_string_list: set dirent range (visible)");

      m_window->set_range(m_list.begin(), m_list.end());
      m_window->mark_dirty();
    } else {
      lt_log_print(torrent::LOG_UI_EVENTS, "element_string_list: set dirent range (hidden)");
    }
  }

  void                next_screen();

private:
  WStringList*        m_window{};
  List                m_list;
};

}

#endif
