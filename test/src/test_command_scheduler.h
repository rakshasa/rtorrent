#include "test/helpers/test_fixture.h"

class TestSchedulerSimple : public test_fixture {
  CPPUNIT_TEST_SUITE(TestSchedulerSimple);

  CPPUNIT_TEST(test_update_refuses_when_resumed_erases_current);
  CPPUNIT_TEST(test_update_refuses_when_resumed_reorders_started);
  CPPUNIT_TEST(test_removed_refuses_when_resumed_hides_other);
  CPPUNIT_TEST(test_full_limit_ignores_started_changes);
  CPPUNIT_TEST(test_hidden_entries_do_not_refuse);
  CPPUNIT_TEST(test_update_skips_empty_slot);
  CPPUNIT_TEST(test_removed_skips_empty_slot);
  CPPUNIT_TEST(test_pause_refuses_when_handler_restores_active);
  CPPUNIT_TEST(test_unlimited_and_zero_limits);
  CPPUNIT_TEST(test_max_downloading_skips_only_unfinished);
  CPPUNIT_TEST(test_max_downloading_added_holds_back_only_unfinished);
  CPPUNIT_TEST(test_max_downloading_removed_starts_next_unfinished);
  CPPUNIT_TEST(test_finished_starts_next_unfinished);
  CPPUNIT_TEST(test_finished_respects_max_active);
  CPPUNIT_TEST(test_finished_does_nothing_without_max_downloading);
  CPPUNIT_TEST(test_update_replaces_excess_unfinished);
  CPPUNIT_TEST(test_pause_refuses_when_handler_restores_downloading);
  CPPUNIT_TEST(test_finishing_starts_next_unfinished);
  CPPUNIT_TEST(test_finishing_after_hash_check_respects_max_active);
  CPPUNIT_TEST(test_hash_check_on_completion_takes_no_slot);
  CPPUNIT_TEST(test_hash_check_of_finished_takes_no_slot);
  CPPUNIT_TEST(test_pausing_frees_slot);
  CPPUNIT_TEST(test_pausing_keeps_views_equal_when_handler_resumes);
  CPPUNIT_TEST(test_update_restarts_download_that_stopped_without_pause);
  CPPUNIT_TEST(test_added_replaces_download_that_stopped_without_pause);
  CPPUNIT_TEST(test_update_keeps_others_when_download_stopped_without_pause);
  CPPUNIT_TEST(test_failed_start_starts_next_unfinished);
  CPPUNIT_TEST(test_hash_failure_starts_next_unfinished);
  CPPUNIT_TEST(test_hash_failure_frees_slot_in_active_handler);
  CPPUNIT_TEST(test_hash_done_starts_next_unfinished);
  CPPUNIT_TEST(test_partially_done_starts_next_unfinished);
  CPPUNIT_TEST(test_selecting_files_updates_downloading);
  CPPUNIT_TEST(test_refusal_from_started_event_is_logged);

  CPPUNIT_TEST_SUITE_END();

public:
  void setUp();
  void tearDown();

  void test_update_refuses_when_resumed_erases_current();
  void test_update_refuses_when_resumed_reorders_started();
  void test_removed_refuses_when_resumed_hides_other();
  void test_full_limit_ignores_started_changes();
  void test_hidden_entries_do_not_refuse();
  void test_update_skips_empty_slot();
  void test_removed_skips_empty_slot();
  void test_pause_refuses_when_handler_restores_active();
  void test_unlimited_and_zero_limits();
  void test_max_downloading_skips_only_unfinished();
  void test_max_downloading_added_holds_back_only_unfinished();
  void test_max_downloading_removed_starts_next_unfinished();
  void test_finished_starts_next_unfinished();
  void test_finished_respects_max_active();
  void test_finished_does_nothing_without_max_downloading();
  void test_update_replaces_excess_unfinished();
  void test_pause_refuses_when_handler_restores_downloading();
  void test_finishing_starts_next_unfinished();
  void test_finishing_after_hash_check_respects_max_active();
  void test_hash_check_on_completion_takes_no_slot();
  void test_hash_check_of_finished_takes_no_slot();
  void test_pausing_frees_slot();
  void test_pausing_keeps_views_equal_when_handler_resumes();
  void test_update_restarts_download_that_stopped_without_pause();
  void test_added_replaces_download_that_stopped_without_pause();
  void test_update_keeps_others_when_download_stopped_without_pause();
  void test_failed_start_starts_next_unfinished();
  void test_hash_failure_starts_next_unfinished();
  void test_hash_failure_frees_slot_in_active_handler();
  void test_hash_done_starts_next_unfinished();
  void test_partially_done_starts_next_unfinished();
  void test_selecting_files_updates_downloading();
  void test_refusal_from_started_event_is_logged();
};
