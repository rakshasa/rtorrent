#include "test/helpers/test_fixture.h"

class TestMagnetMerge : public test_fixture {
  CPPUNIT_TEST_SUITE(TestMagnetMerge);

  CPPUNIT_TEST(test_adds_missing_trackers);
  CPPUNIT_TEST(test_is_idempotent);
  CPPUNIT_TEST(test_rejects_unknown_hash_and_invalid_uri);
  CPPUNIT_TEST(test_load_merge_trackers_command);
  CPPUNIT_TEST(test_duplicate_magnet_error);

  CPPUNIT_TEST_SUITE_END();

public:
  void setUp();
  void tearDown();

  void test_adds_missing_trackers();
  void test_is_idempotent();
  void test_rejects_unknown_hash_and_invalid_uri();
  void test_load_merge_trackers_command();
  void test_duplicate_magnet_error();
};
