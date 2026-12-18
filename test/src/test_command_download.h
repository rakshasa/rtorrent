#include "core/download_list.h"
#include "test/helpers/test_fixture.h"

class TestCommandDownload : public test_fixture {
  CPPUNIT_TEST_SUITE(TestCommandDownload);

  CPPUNIT_TEST(test_name_or_base64);
  CPPUNIT_TEST(test_name_or_as_binary);
  CPPUNIT_TEST(test_empty_file_list_base_path);
  CPPUNIT_TEST(test_directory_validation);
  CPPUNIT_TEST(test_tracker_message_follows_enabled_tracker_results);
  CPPUNIT_TEST(test_tracker_message_reports_failure_with_dht_success);

  CPPUNIT_TEST(test_activity_statistics);
  CPPUNIT_TEST_SUITE_END();

public:
  void setUp();
  void tearDown();

  void test_activity_statistics();
  void test_name_or_base64();
  void test_name_or_as_binary();
  void test_empty_file_list_base_path();
  void test_directory_validation();
  void test_tracker_message_follows_enabled_tracker_results();
  void test_tracker_message_reports_failure_with_dht_success();

private:
  core::DownloadList m_list;
};
