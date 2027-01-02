TESTS = \
	rtorrent_Test_Core \
	rtorrent_Test_Rpc \
	rtorrent_Test_Src

check_PROGRAMS = $(TESTS)

rtorrent_Test_LDADD = \
	../src/libsub_root.a

rtorrent_Test_Core_LDADD = $(rtorrent_Test_LDADD)
rtorrent_Test_Rpc_LDADD = $(rtorrent_Test_LDADD)
rtorrent_Test_Src_LDADD = $(rtorrent_Test_LDADD)

rtorrent_Test_Common = \
	main.cc \
	\
	helpers/assert.h \
	helpers/mock_compare.h \
	helpers/mock_function.cc \
	helpers/mock_function.h \
	helpers/progress_listener.cc \
	helpers/progress_listener.h \
	helpers/protectors.cc \
	helpers/protectors.h \
	helpers/test_fixture.cc \
	helpers/test_fixture.h \
	helpers/test_main_thread.cc \
	helpers/test_main_thread.h \
	helpers/test_thread.cc \
	helpers/test_thread.h \
	helpers/test_utils.h \
	helpers/utils.h

rtorrent_Test_Core_SOURCES = $(rtorrent_Test_Common) \
	core/test_magnet_merge.cc \
	core/test_magnet_merge.h \
	core/test_view.cc \
	core/test_view.h

rtorrent_Test_Rpc_SOURCES = $(rtorrent_Test_Common) \
	rpc/test_command.cc \
	rpc/test_command.h \
	rpc/test_command_map.cc \
	rpc/test_command_map.h \
	rpc/test_command_scheduler.cc \
	rpc/test_command_scheduler.h \
	rpc/test_jsonrpc.cc \
	rpc/test_jsonrpc.h \
	rpc/test_xmlrpc.cc \
	rpc/test_xmlrpc.h \
	rpc/test_command_slot.cc \
	rpc/test_command_slot.h \
	rpc/test_object_storage.cc \
	rpc/test_object_storage.h \
	rpc/test_parse.cc \
	rpc/test_parse.h \
	rpc/test_parse_commands.cc \
	rpc/test_parse_commands.h \
	rpc/test_parse_options.cc \
	rpc/test_parse_options.h \
	rpc/test_rpc_manager.cc \
	rpc/test_rpc_manager.h

rtorrent_Test_Src_SOURCES = $(rtorrent_Test_Common) \
	src/test_command_download.cc \
	src/test_command_download.h \
	src/test_command_dynamic.cc \
	src/test_command_dynamic.h \
	src/test_command_events.cc \
	src/test_command_events.h \
	src/test_command_groups.cc \
	src/test_command_groups.h \
	src/test_command_ip.cc \
	src/test_command_ip.h \
	src/test_command_system.cc \
	src/test_command_system.h \
	src/test_command_path.cc \
	src/test_command_path.h \
	src/test_command_scheduler.cc \
	src/test_command_scheduler.h \
	src/test_command_string.cc \
	src/test_command_string.h \
	src/test_command_throttle.cc \
	src/test_command_throttle.h \
	src/test_command_tracker.cc \
	src/test_command_tracker.h \
	src/test_download_list.cc \
	src/test_download_list.h \
	src/test_input_path_input.cc \
	src/test_input_path_input.h \
	src/test_session_commit.cc \
	src/test_session_commit.h \
	src/test_session_manager.cc \
	src/test_session_manager.h \
	src/test_session_storer.cc \
	src/test_session_storer.h \
	src/test_setup.cc \
	src/test_setup.h \
	src/test_ui_download_list.cc \
	src/test_ui_download_list.h \
	src/test_watch_ready_queue.cc \
	src/test_watch_ready_queue.h

rtorrent_Test_Core_CXXFLAGS = $(CPPUNIT_CFLAGS)
rtorrent_Test_Core_LDFLAGS = $(CPPUNIT_LIBS) -ldl
rtorrent_Test_Rpc_CXXFLAGS = $(CPPUNIT_CFLAGS)
rtorrent_Test_Rpc_LDFLAGS = $(CPPUNIT_LIBS) -ldl
rtorrent_Test_Src_CXXFLAGS = $(CPPUNIT_CFLAGS)
rtorrent_Test_Src_LDFLAGS = $(CPPUNIT_LIBS) -ldl

AM_CPPFLAGS = -I$(srcdir) -I$(top_srcdir) -I$(top_srcdir)/src
