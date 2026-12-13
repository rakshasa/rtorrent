#ifndef RTORRENT_RPC_PARSE_COMMANDS_H
#define RTORRENT_RPC_PARSE_COMMANDS_H

#include <string>
#include <cstring>
#include <functional>
#include <utility>
#include <vector>

#include "xmlrpc.h"
#include "rpc_manager.h"

namespace core {
  class Download;
}

namespace rpc {

typedef std::pair<torrent::Object, const char*> parse_command_type;

// The generic parse command function, used by the rest. At some point
// the 'download' parameter should be replaced by a more generic one.
parse_command_type     parse_command(target_type target, const char* first, const char* last);

// The optional 'after_each' is called after every command, and may throw to
// stop the rest.
torrent::Object        parse_command_multiple(target_type target, const char* first, const char* last,
                                              const std::function<void()>& after_each = {});

void                   parse_command_execute(target_type target, torrent::Object* object);

void                   log_nothrow_input_error(const torrent::input_error& e);

inline torrent::Object parse_command_single(target_type target, const char* first)   { return parse_command(target, first, first + std::strlen(first)).first; }
inline torrent::Object parse_command_multiple(target_type target, const char* first) { return parse_command_multiple(target, first, first + std::strlen(first)); }

bool                   parse_command_file(const std::string& path);
const char*            parse_command_name(const char* first, const char* last, std::string* dest);

inline torrent::Object
parse_command_single(target_type target, const std::string& cmd) {
  return parse_command(target, cmd.c_str(), cmd.c_str() + cmd.size()).first;
}

// Parse one RPC command without executing it. Repeated evaluations can use
// call_object on the result, which handles per-target argument expansion.
torrent::Object        parse_command_object(const char* first, const char* last);

inline torrent::Object parse_command_object(const std::string& cmd) {
  return parse_command_object(cmd.c_str(), cmd.c_str() + cmd.size());
}

// Prepare a multicall's commands once, on the first target that uses them. This
// keeps empty target lists from parsing commands that would never be evaluated.
struct preparsed_commands : public std::vector<torrent::Object> {
  explicit preparsed_commands(std::function<void(preparsed_commands&)> prepare)
    : m_prepare(std::move(prepare)) {}

  void prepare_if_needed() {
    if (m_prepare) {
      // Clear before invoking: the callback may inspect this vector, and a
      // throwing callback must not be run again against partially added items.
      auto prepare = std::move(m_prepare);
      m_prepare = {};
      prepare(*this);
    }
  }

private:
  std::function<void(preparsed_commands&)> m_prepare;
};

inline torrent::Object
parse_command_multiple_std(const std::string& cmd, target_type target = rpc::make_target(),
                           const std::function<void()>& after_each = {}) {
  return parse_command_multiple(target, cmd.c_str(), cmd.c_str() + cmd.size(), after_each);
}

inline void
parse_command_single_std(const std::string& cmd) {
  parse_command(make_target(), cmd.c_str(), cmd.c_str() + cmd.size());
}

inline torrent::Object
parse_command_multiple_d_nothrow(core::Download* download, const std::string& cmd) {
  try {
    return parse_command_multiple(make_target(download), cmd.c_str(), cmd.c_str() + cmd.size());
  } catch (torrent::input_error& e) {
    log_nothrow_input_error(e);
    return torrent::Object();
  }
}

inline torrent::Object call_command       (const char* key, const torrent::Object& obj = torrent::Object(), target_type target = make_target()) { return commands.call_command(key, obj, target); }
inline std::string     call_command_string(const char* key, target_type target = make_target()) { return commands.call_command(key, torrent::Object(), target).as_string(); }
inline int64_t         call_command_value (const char* key, target_type target = make_target()) { return commands.call_command(key, torrent::Object(), target).as_value(); }

inline void            call_command_set_string(const char* key, const std::string& arg)            { commands.call_command(key, torrent::Object(arg)); }
inline void            call_command_set_std_string(const std::string& key, const std::string& arg) { commands.call_command(key.c_str(), torrent::Object(arg)); }
inline void            call_command_set_value(const char* key, int64_t arg, target_type target = make_target()) { commands.call_command(key, torrent::Object(arg), target); }

inline torrent::Object
call_command_d_range(const char* key, core::Download* download, torrent::Object::list_const_iterator first, torrent::Object::list_const_iterator last) {
  // Change to using range ctor.
  torrent::Object rawArgs = torrent::Object::create_list();
  torrent::Object::list_type& args = rawArgs.as_list();
  
  while (first != last)
    args.push_back(*first++);

  return commands.call_command_d(key, download, rawArgs);
}

// A command that call_object() can run. Only 'foo=...' strings for now, as the
// bencode parser cannot hold the dict_key form that '(foo, ...)' parses into.
bool            is_valid_command(const torrent::Object& command);

torrent::Object call_object(const torrent::Object& command, target_type target = make_target());

inline torrent::Object
call_object_nothrow(const torrent::Object& command, target_type target = make_target()) {
  try {
    return call_object(command, target);
  } catch (torrent::input_error& e) {
    log_nothrow_input_error(e);
    return torrent::Object();
  }
}

inline torrent::Object
call_object_d_nothrow(const torrent::Object& command, core::Download* download) {
  try {
    return call_object(command, make_target(download));
  } catch (torrent::input_error& e) {
    log_nothrow_input_error(e);
    return torrent::Object();
  }
}

//
//
//

const torrent::Object
command_function_call_object(const torrent::Object& cmd, target_type target, const torrent::Object& args);

inline const torrent::Object
command_function_call_str(const std::string& cmd, target_type target, const torrent::Object& args) {
  return command_function_call_object(torrent::Object(cmd), target, args);
}

}

#endif
