#include <unity.h>
#include <string.h>
#include "TermRecord.h"

using namespace fanlogic;

void setUp() {}
void tearDown() {}

// .noinit after a power cycle: whatever was in RAM.
static TermRecord garbage() {
  TermRecord r;
  memset(&r, 0xA5, sizeof(r));
  return r;
}

static char out[161];                                   // one RTERM line (CON_LINE_MAX 160)

void test_garbage_gives_no_line() {
  TermRecord r = garbage();
  TEST_ASSERT_FALSE(termRecordValid(r));
  strcpy(out, "stale");
  TEST_ASSERT_EQUAL(0, restartReport(r, 9, out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("", out);
  TEST_ASSERT_FALSE(termRecordValid(r));               // nothing sealed it
}

void test_set_makes_it_valid_with_its_target() {
  TermRecord r = garbage();
  TEST_ASSERT_TRUE(termRecordSet(r, 3));
  TEST_ASSERT_TRUE(termRecordValid(r));
  TEST_ASSERT_EQUAL_UINT8(3, r.target);
  TEST_ASSERT_TRUE(termRecordSet(r, 20));              // the next WCB that commands the fan
  TEST_ASSERT_TRUE(termRecordValid(r));
  TEST_ASSERT_EQUAL_UINT8(20, r.target);
}

// Set on garbage starts afresh: garbage's 0xA5 bytes are neither
// "in maintenance" nor "planned".
void test_set_on_garbage_clears_the_flags() {
  TermRecord r = garbage();
  termRecordSet(r, 4);
  TEST_ASSERT_EQUAL(23, restartReport(r, 9, out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("[fan] restarted (rst=9)", out);
}

void test_a_damaged_check_gives_no_line() {
  TermRecord r = garbage();
  termRecordSet(r, 3);
  r.check ^= 1;
  TEST_ASSERT_FALSE(termRecordValid(r));
  TEST_ASSERT_EQUAL(0, restartReport(r, 9, out, sizeof(out)));
  TermRecord s = garbage();
  termRecordSet(s, 3);
  s.maint ^= 1;                                        // a flipped bit in a field the check covers
  TEST_ASSERT_FALSE(termRecordValid(s));
  TEST_ASSERT_EQUAL(0, restartReport(s, 9, out, sizeof(out)));
}

void test_target_0_or_21_is_invalid() {
  TermRecord r = garbage();
  TEST_ASSERT_FALSE(termRecordSet(r, 0));
  TEST_ASSERT_FALSE(termRecordValid(r));
  TEST_ASSERT_FALSE(termRecordSet(r, 21));
  TEST_ASSERT_FALSE(termRecordValid(r));
  termRecordSet(r, 5);
  TEST_ASSERT_FALSE(termRecordSet(r, 0));              // a valid record keeps its target
  TEST_ASSERT_EQUAL_UINT8(5, r.target);
  TEST_ASSERT_TRUE(termRecordValid(r));
  // A record sealed with a target out of range (not written by this code) is refused too.
  r.target = 21;
  termRecordSeal(r);
  TEST_ASSERT_FALSE(termRecordValid(r));
  r.target = 0;
  termRecordSeal(r);
  TEST_ASSERT_FALSE(termRecordValid(r));
  TEST_ASSERT_EQUAL(0, restartReport(r, 9, out, sizeof(out)));
}

void test_brownout_in_maintenance_then_on_the_mesh() {
  TermRecord r = garbage();
  termRecordSet(r, 2);
  termRecordSetMaint(r, true);
  int n = restartReport(r, 9, out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING("[fan] restarted (rst=9), in maintenance", out);
  TEST_ASSERT_EQUAL((int)strlen(out), n);
  // The new boot is on the mesh: a second restart from the same record says so.
  TEST_ASSERT_TRUE(termRecordValid(r));
  TEST_ASSERT_EQUAL_UINT8(2, r.target);
  restartReport(r, 9, out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING("[fan] restarted (rst=9)", out);
}

void test_returning_to_the_mesh_clears_maint() {
  TermRecord r = garbage();
  termRecordSet(r, 2);
  termRecordSetMaint(r, true);
  termRecordSetMaint(r, false);
  TEST_ASSERT_TRUE(termRecordValid(r));
  restartReport(r, 9, out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING("[fan] restarted (rst=9)", out);
}

void test_planned_wording_once() {
  TermRecord r = garbage();
  termRecordSet(r, 7);
  termRecordSetPlanned(r);
  restartReport(r, 3, out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING("[fan] restarted after an OTA or restart (rst=3)", out);
  restartReport(r, 3, out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING("[fan] restarted (rst=3)", out);
}

// The reboot that ends an OTA happens in maintenance: it is planned.
void test_planned_wins_over_maint() {
  TermRecord r = garbage();
  termRecordSet(r, 7);
  termRecordSetMaint(r, true);
  termRecordSetPlanned(r);
  restartReport(r, 3, out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING("[fan] restarted after an OTA or restart (rst=3)", out);
  restartReport(r, 3, out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING("[fan] restarted (rst=3)", out);
}

// An ESP-only power-on reset (a deep supply dip) keeps RAM: reported too.
void test_power_on_reset_with_a_valid_record_gives_a_line() {
  TermRecord r = garbage();
  termRecordSet(r, 1);
  TEST_ASSERT_TRUE(restartReport(r, 1, out, sizeof(out)) > 0);
  TEST_ASSERT_EQUAL_STRING("[fan] restarted (rst=1)", out);
}

// Nobody has commanded the fan yet (no target): flags have nowhere to go.
void test_flags_on_an_invalid_record_do_nothing() {
  TermRecord r = garbage();
  termRecordSetMaint(r, true);
  termRecordSetPlanned(r);
  TEST_ASSERT_FALSE(termRecordValid(r));
  TEST_ASSERT_EQUAL(0, restartReport(r, 9, out, sizeof(out)));
}

void test_a_short_buffer_gives_minus_one_and_still_clears_the_flags() {
  TermRecord r = garbage();
  termRecordSet(r, 2);
  termRecordSetMaint(r, true);
  char small[20];
  TEST_ASSERT_EQUAL(-1, restartReport(r, 9, small, sizeof(small)));
  TEST_ASSERT_TRUE(termRecordValid(r));
  TEST_ASSERT_EQUAL_UINT8(2, r.target);
  char exact[24];                                       // "[fan] restarted (rst=9)" is 23
  TEST_ASSERT_EQUAL(23, restartReport(r, 9, exact, sizeof(exact)));
  TEST_ASSERT_EQUAL_STRING("[fan] restarted (rst=9)", exact);
  TEST_ASSERT_EQUAL(-1, restartReport(r, 10, exact, sizeof(exact)));   // "(rst=10)" is one longer
}

void test_the_record_survives_a_copy() {
  TermRecord r = garbage();
  termRecordSet(r, 9);
  termRecordSetMaint(r, true);
  TermRecord copy;
  memcpy(&copy, &r, sizeof(r));
  TEST_ASSERT_TRUE(termRecordValid(copy));
  restartReport(copy, 9, out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING("[fan] restarted (rst=9), in maintenance", out);
}

void test_boot_line_gets_its_reset_reason() {
  char line[64] = "[fan] MCU at connect: settings not read; clip ?";
  int n = bootLineAddRst(line, sizeof(line), 9);
  TEST_ASSERT_EQUAL_STRING("[fan] MCU at connect: settings not read; clip ?; rst=9", line);
  TEST_ASSERT_EQUAL((int)strlen(line), n);
}

void test_boot_line_unchanged_when_rst_does_not_fit() {
  char line[52] = "[fan] MCU at connect: settings not read; clip ?";   // 47 chars
  TEST_ASSERT_EQUAL(47, bootLineAddRst(line, sizeof(line), 9));       // "; rst=9" needs 55 bytes
  TEST_ASSERT_EQUAL_STRING("[fan] MCU at connect: settings not read; clip ?", line);
  char fits[55] = "[fan] MCU at connect: settings not read; clip ?";
  TEST_ASSERT_EQUAL(54, bootLineAddRst(fits, sizeof(fits), 9));
  TEST_ASSERT_EQUAL_STRING("[fan] MCU at connect: settings not read; clip ?; rst=9", fits);
}

// 0.9.30: the fan restarted itself on a brownout it could not ride out.
void test_brownout_restart_says_why_once() {
  TermRecord r = garbage();
  termRecordSet(r, 4);
  termRecordSetBrownout(r, 1);
  restartReport(r, 9, out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING("[fan] restarted (rst=9), brownout too long", out);
  restartReport(r, 9, out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING("[fan] restarted (rst=9)", out);
  termRecordSetBrownout(r, 2);
  termRecordSetMaint(r, true);
  restartReport(r, 9, out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING("[fan] restarted (rst=9), brownout storm, in maintenance", out);
}

// Not "restarted after": DroidNet reads that prefix as a planned restart.
void test_brownout_restart_is_not_planned_wording() {
  TermRecord r = garbage();
  termRecordSet(r, 4);
  termRecordSetBrownout(r, 1);
  restartReport(r, 9, out, sizeof(out));
  TEST_ASSERT_TRUE(strncmp(out, "[fan] restarted after", 21) != 0);
}

// A record written by 0.9.29 or older has why = 0 (its pad byte).
void test_unknown_why_reads_as_none() {
  TermRecord r = garbage();
  termRecordSet(r, 4);
  r.why = 7;
  termRecordSeal(r);
  restartReport(r, 9, out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING("[fan] restarted (rst=9)", out);
  TermRecord bad = garbage();
  termRecordSetBrownout(bad, 1);                        // nobody to tell
  TEST_ASSERT_FALSE(termRecordValid(bad));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_garbage_gives_no_line);
  RUN_TEST(test_set_makes_it_valid_with_its_target);
  RUN_TEST(test_set_on_garbage_clears_the_flags);
  RUN_TEST(test_a_damaged_check_gives_no_line);
  RUN_TEST(test_target_0_or_21_is_invalid);
  RUN_TEST(test_brownout_in_maintenance_then_on_the_mesh);
  RUN_TEST(test_returning_to_the_mesh_clears_maint);
  RUN_TEST(test_planned_wording_once);
  RUN_TEST(test_planned_wins_over_maint);
  RUN_TEST(test_power_on_reset_with_a_valid_record_gives_a_line);
  RUN_TEST(test_flags_on_an_invalid_record_do_nothing);
  RUN_TEST(test_a_short_buffer_gives_minus_one_and_still_clears_the_flags);
  RUN_TEST(test_the_record_survives_a_copy);
  RUN_TEST(test_boot_line_gets_its_reset_reason);
  RUN_TEST(test_boot_line_unchanged_when_rst_does_not_fit);
  RUN_TEST(test_brownout_restart_says_why_once);
  RUN_TEST(test_brownout_restart_is_not_planned_wording);
  RUN_TEST(test_unknown_why_reads_as_none);
  return UNITY_END();
}
