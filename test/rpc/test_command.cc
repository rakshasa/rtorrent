#include "config.h"

#include "test/rpc/test_command.h"

#include <cstring>
#include <memory>
#include <string>
#include <torrent/exceptions.h>
#include <torrent/object.h>
#include <torrent/runtime/download_manager.h>
#include <torrent/torrent.h>

#include "command_helpers.h"
#include "control.h"
#include "core/download.h"
#include "core/download_list.h"
#include "core/manager.h"
#include "globals.h"
#include "rpc/command.h"
#include "rpc/parse_commands.h"
#include "session/thread_session.h"

CPPUNIT_TEST_SUITE_REGISTRATION(TestCommand);

namespace {

int64_t ran_count = 0;

core::Download*
insert_download(const std::string& name) {
  torrent::Object info = torrent::Object::create_map();
  info.insert_key("name", name);
  info.insert_key("length", int64_t{16});
  info.insert_key("piece length", int64_t{262144});
  info.insert_key("pieces", std::string(20, char(0)));

  auto object = new torrent::Object(torrent::Object::create_map());
  object->insert_key("info", info);

  auto download = new core::Download(torrent::runtime::download_manager()->add_new(std::unique_ptr<torrent::Object>(object), 0));
  control->core()->download_list()->insert(download);

  return download;
}

// The two commands, as a list and as a multi-handler with keys in that order.
torrent::Object
command_list(const char* first, const char* second) {
  auto list = torrent::Object::create_list();
  list.as_list().push_back(rpc::parse_command_object(first));
  list.as_list().push_back(rpc::parse_command_object(second));
  return list;
}

torrent::Object
command_map(const char* first, const char* second) {
  auto map = torrent::Object::create_map();
  map.insert_key("a", rpc::parse_command_object(first));
  map.insert_key("b", rpc::parse_command_object(second));
  return map;
}

} // namespace

void
TestCommand::setUp() {
  test_fixture::setUp();

  // DownloadManager::add_new() opens a socket through the mocked fd functions,
  // and DownloadList::erase() needs the session manager.
  mock_redirect_defaults();

  torrent::initialize_main_thread();
  torrent::initialize();
  session::ThreadSession::create_thread();

  if (control == nullptr)
    control = new Control;

  if (!rpc::commands.has("test.erase")) {
    CMD2_DL("test.erase", [](core::Download* download, auto&) {
      control->core()->download_list()->erase_ptr(download);
      return torrent::Object();
    });
    CMD2_ANY("test.ran", [](auto, auto&) { return torrent::Object(++ran_count); });
  }

  ran_count = 0;
}

void
TestCommand::tearDown() {
  control->core()->download_list()->clear();

  session::ThreadSession::destroy_thread();
  torrent::cleanup();

  test_fixture::tearDown();
}

bool
command_stack_all_empty() {
  return std::all_of(rpc::command_base::stack_begin(), rpc::command_base::stack_end(),
                     [](auto& obj) { return obj.is_empty(); });
}

void
TestCommand::test_stack() {
  torrent::Object::list_type args;
  rpc::command_base::stack_type stack;
  torrent::Object* last_stack;

  // Test empty stack.
  CPPUNIT_ASSERT(command_stack_all_empty());

  last_stack = rpc::command_base::push_stack(args, &stack);
  CPPUNIT_ASSERT(command_stack_all_empty());

  rpc::command_base::pop_stack(&stack, last_stack);
  CPPUNIT_ASSERT(command_stack_all_empty());

  // Test stack with one.
  args.push_back(int64_t(1));

  last_stack = rpc::command_base::push_stack(args, &stack);
  CPPUNIT_ASSERT(!command_stack_all_empty());
  CPPUNIT_ASSERT(rpc::command_base::stack_begin()->as_value() == 1);

  rpc::command_base::pop_stack(&stack, last_stack);
  CPPUNIT_ASSERT(command_stack_all_empty());

  // Test stack with two
  args.clear();
  args.push_back(int64_t(2));
  args.push_back(int64_t(3));

  last_stack = rpc::command_base::push_stack(args, &stack);
  CPPUNIT_ASSERT(!command_stack_all_empty());
  CPPUNIT_ASSERT(rpc::command_base::current_stack[0].as_value() == 2);
  CPPUNIT_ASSERT(rpc::command_base::current_stack[1].as_value() == 3);

  rpc::command_base::pop_stack(&stack, last_stack);
  CPPUNIT_ASSERT(command_stack_all_empty());
}

void
TestCommand::test_stack_double() {
  torrent::Object::list_type args;
  rpc::command_base::stack_type stack_first;
  rpc::command_base::stack_type stack_second;
  torrent::Object* last_stack_first;
  torrent::Object* last_stack_second;

  // Test double-stacked.
  args.push_back(int64_t(1));

  last_stack_first = rpc::command_base::push_stack(args, &stack_first);
  CPPUNIT_ASSERT(!command_stack_all_empty());
  CPPUNIT_ASSERT(rpc::command_base::current_stack[0].as_value() == 1);

  args.clear();
  args.push_back(int64_t(2));
  args.push_back(int64_t(3));

  last_stack_second = rpc::command_base::push_stack(args, &stack_second);
  CPPUNIT_ASSERT(!command_stack_all_empty());

  CPPUNIT_ASSERT(rpc::command_base::current_stack[0].as_value() == 2);
  CPPUNIT_ASSERT(rpc::command_base::current_stack[1].as_value() == 3);

  rpc::command_base::pop_stack(&stack_second, last_stack_second);
  CPPUNIT_ASSERT(!command_stack_all_empty());
  CPPUNIT_ASSERT(rpc::command_base::current_stack[0].as_value() == 1);

  rpc::command_base::pop_stack(&stack_first, last_stack_first);
  CPPUNIT_ASSERT(command_stack_all_empty());
}

void
TestCommand::test_is_valid_command() {
  CPPUNIT_ASSERT(rpc::is_valid_command(std::string("d.custom1.set=label")));
  CPPUNIT_ASSERT(rpc::is_valid_command(std::string(" \td.stop = ")));
  CPPUNIT_ASSERT(rpc::is_valid_command(std::string("d.start=;d.stop=")));

  CPPUNIT_ASSERT(!rpc::is_valid_command(std::string()));
  CPPUNIT_ASSERT(!rpc::is_valid_command(std::string("d.stop")));
  CPPUNIT_ASSERT(!rpc::is_valid_command(std::string("=label")));
  CPPUNIT_ASSERT(!rpc::is_valid_command(std::string("1d.stop=")));
  CPPUNIT_ASSERT(!rpc::is_valid_command(std::string("d stop=")));
  CPPUNIT_ASSERT(!rpc::is_valid_command(int64_t(1)));
  CPPUNIT_ASSERT(!rpc::is_valid_command(torrent::Object::create_list()));
}

void
TestCommand::test_preparsed_commands() {
  unsigned int prepare_count = 0;
  rpc::preparsed_commands commands([&prepare_count](auto& prepared) {
    ++prepare_count;
    // Reentrant access must not invoke the same callback recursively.
    prepared.prepare_if_needed();
    prepared.push_back(rpc::parse_command_object("string.length=abc"));
  });

  CPPUNIT_ASSERT_EQUAL(0u, prepare_count);
  CPPUNIT_ASSERT(commands.empty());

  commands.prepare_if_needed();
  CPPUNIT_ASSERT_EQUAL(1u, prepare_count);

  size_t count = 0;
  for (auto& itr : commands) {
    CPPUNIT_ASSERT(itr.is_dict_key());
    ++count;
  }

  CPPUNIT_ASSERT_EQUAL(size_t(1), count);
  CPPUNIT_ASSERT_EQUAL(1u, prepare_count);

  for (auto& itr : commands)
    CPPUNIT_ASSERT(itr.is_dict_key());

  CPPUNIT_ASSERT_EQUAL(1u, prepare_count);
}

void
TestCommand::test_parse_command_object() {
  auto command = rpc::parse_command_object("\tstring.length=abc  ");
  CPPUNIT_ASSERT(command.is_dict_key());
  CPPUNIT_ASSERT_EQUAL(std::string("string.length"), command.as_dict_key());

  // This helper has no way to return the next-command pointer, so it must not
  // silently accept a multipart command separated by ';'.
  CPPUNIT_ASSERT_THROW(rpc::parse_command_object("string.length=abc;string.length=def"), torrent::input_error);

  // Unlike parse_command (which parses command files), this helper handles one
  // multicall command and must reject newline boundaries, including CRLF.
  CPPUNIT_ASSERT_THROW(rpc::parse_command_object("string.length=abc\nstring.length=def"), torrent::input_error);
  CPPUNIT_ASSERT_THROW(rpc::parse_command_object("string.length=abc\r\nstring.length=def"), torrent::input_error);
}

// A comment runs to the end of its line, so the next command starts after the
// ';' or newline that ends it.
void
TestCommand::test_parse_command_comment() {
  const char* commands = " #comment;#comment\n#comment";
  const char* last     = commands + std::strlen(commands);

  auto        result = rpc::parse_command(rpc::make_target(), commands, last);
  CPPUNIT_ASSERT_EQUAL(std::string("#comment\n#comment"), std::string(result.second, last));

  result = rpc::parse_command(rpc::make_target(), result.second, last);
  CPPUNIT_ASSERT_EQUAL(std::string("#comment"), std::string(result.second, last));

  result = rpc::parse_command(rpc::make_target(), result.second, last);
  CPPUNIT_ASSERT(result.second == last);

  CPPUNIT_ASSERT(rpc::parse_command_multiple(rpc::make_target(), commands, last).is_empty());
}

// The callback runs after each command of a ';'-separated string, and a throw
// from it stops the commands that follow.
void
TestCommand::test_parse_command_multiple_after_each() {
  static int64_t command_count = 0;

  if (!rpc::commands.has("test.command.count"))
    CMD2_ANY("test.command.count", [](auto, auto&) { return torrent::Object(++command_count); });

  const char* commands = "test.command.count=;test.command.count=;test.command.count=";
  const char* last     = commands + std::strlen(commands);
  int         calls    = 0;

  command_count = 0;
  rpc::parse_command_multiple(rpc::make_target(), commands, last, [&calls]() { calls++; });

  CPPUNIT_ASSERT_EQUAL(int64_t(3), command_count);
  CPPUNIT_ASSERT_EQUAL(3, calls);

  command_count = 0;
  calls         = 0;

  CPPUNIT_ASSERT_THROW(rpc::parse_command_multiple(rpc::make_target(), commands, last, [&calls]() {
                           if (++calls == 2)
                             throw torrent::input_error("stop");
                         }),
                       torrent::input_error);

  CPPUNIT_ASSERT_EQUAL(int64_t(2), command_count);
  CPPUNIT_ASSERT_EQUAL(2, calls);
}

// 'test.erase' erases the download it is called on. Each form runs on a new
// download, and 'test.ran' after the erase must not get the erased download.
void
TestCommand::test_call_object_stops_at_erased_download() {
  auto string = torrent::Object(std::string("test.erase= ;test.ran="));
  auto list   = command_list("test.erase=", "test.ran=");
  auto map    = command_map("test.erase=", "test.ran=");

  CPPUNIT_ASSERT_THROW(rpc::call_object(string, rpc::make_target(insert_download("string"))), torrent::input_error);
  CPPUNIT_ASSERT_THROW(rpc::call_object(list, rpc::make_target(insert_download("list"))), torrent::input_error);
  CPPUNIT_ASSERT_THROW(rpc::call_object(map, rpc::make_target(insert_download("map"))), torrent::input_error);

  CPPUNIT_ASSERT_EQUAL(int64_t(0), ran_count);
  CPPUNIT_ASSERT(control->core()->download_list()->empty());
}

// Erasing in the last command, as in "d.stop= ;d.close= ;d.erase=", is not an
// error.
void
TestCommand::test_call_object_erase_in_last_command() {
  auto string = torrent::Object(std::string("test.ran= ;test.erase="));
  auto list   = command_list("test.ran=", "test.erase=");
  auto map    = command_map("test.ran=", "test.erase=");

  rpc::call_object(string, rpc::make_target(insert_download("string")));
  rpc::call_object(list, rpc::make_target(insert_download("list")));
  rpc::call_object(map, rpc::make_target(insert_download("map")));

  CPPUNIT_ASSERT_EQUAL(int64_t(3), ran_count);
  CPPUNIT_ASSERT(control->core()->download_list()->empty());
}
