#include <unity.h>
#include <string.h>
#include "BrownoutRide.h"

using namespace fanlogic;

void setUp() {}
void tearDown() {}

static char out[200];

// One dip from `at`, low for `lowMs` looks, then one clear look.
static BodVerdict dip(BrownoutRide& r, uint32_t at, uint32_t lowMs, bool maint = false) {
  r.dipStart(at, maint);
  BodVerdict v = BodVerdict::MEASURING;
  uint32_t t = at;
  for (uint32_t i = 0; i < lowMs && v == BodVerdict::MEASURING; i++) v = r.poll(++t, true);
  if (v == BodVerdict::MEASURING) v = r.poll(++t, false);
  return v;
}

void test_nothing_to_measure_is_idle() {
  BrownoutRide r;
  TEST_ASSERT_FALSE(r.measuring());
  TEST_ASSERT_EQUAL((int)BodVerdict::IDLE, (int)r.poll(5, true));
  TEST_ASSERT_EQUAL_UINT32(0, r.quietIn(5));
  TEST_ASSERT_EQUAL_UINT32(0, r.ridden());
}

void test_a_short_dip_is_ridden_and_counted() {
  BrownoutRide r;
  r.dipStart(1000, false);
  TEST_ASSERT_TRUE(r.measuring());
  TEST_ASSERT_EQUAL((int)BodVerdict::MEASURING, (int)r.poll(1001, true));
  TEST_ASSERT_EQUAL((int)BodVerdict::RIDDEN, (int)r.poll(1002, false));
  TEST_ASSERT_FALSE(r.measuring());
  TEST_ASSERT_EQUAL_UINT32(1, r.ridden());
  TEST_ASSERT_EQUAL_UINT32(2, r.longestMs());           // interrupt to the first clear look
}

void test_a_dip_gone_by_the_first_look_counts_one_ms_at_least() {
  BrownoutRide r;
  r.dipStart(1000, false);
  TEST_ASSERT_EQUAL((int)BodVerdict::RIDDEN, (int)r.poll(1000, false));
  TEST_ASSERT_EQUAL_UINT32(1, r.longestMs());
}

void test_still_low_at_the_long_limit_restarts() {
  BrownoutRide r;
  r.dipStart(5000, false);
  for (uint32_t t = 5001; t < 5000 + BOD_LONG_MS; t++) TEST_ASSERT_EQUAL((int)BodVerdict::MEASURING, (int)r.poll(t, true));
  BodVerdict v = r.poll(5000 + BOD_LONG_MS, true);
  TEST_ASSERT_EQUAL((int)BodVerdict::RESTART_LONG, (int)v);
  TEST_ASSERT_EQUAL((int)BodWhy::LONG, (int)r.why(v));
}

// A dip that ends just under the limit is ridden: the limit is on time, not looks.
void test_a_dip_just_under_the_limit_is_ridden() {
  BrownoutRide r;
  TEST_ASSERT_EQUAL((int)BodVerdict::RIDDEN, (int)dip(r, 100, BOD_LONG_MS - 2));
  TEST_ASSERT_EQUAL_UINT32(BOD_LONG_MS - 1, r.longestMs());
}

// A starved poller that looks late still restarts on the elapsed time.
void test_a_late_look_still_sees_the_time() {
  BrownoutRide r;
  r.dipStart(100, false);
  TEST_ASSERT_EQUAL((int)BodVerdict::RESTART_LONG, (int)r.poll(100 + BOD_LONG_MS + 30, true));
}

void test_many_dips_in_a_second_restart() {
  BrownoutRide r;
  uint32_t t = 10000;
  BodVerdict v = BodVerdict::IDLE;
  for (int i = 0; i < BOD_STORM_DIPS - 1; i++, t += 40) TEST_ASSERT_EQUAL((int)BodVerdict::RIDDEN, (int)dip(r, t, 1));
  v = dip(r, t, 1);                                      // the 20th within 1 s
  TEST_ASSERT_EQUAL((int)BodVerdict::RESTART_STORM, (int)v);
  TEST_ASSERT_EQUAL((int)BodWhy::STORM, (int)r.why(v));
}

// The same number of dips spread over more than the window rides on.
void test_spread_dips_are_no_storm() {
  BrownoutRide r;
  uint32_t t = 10000;
  for (int i = 0; i < 200; i++, t += 60) TEST_ASSERT_EQUAL((int)BodVerdict::RIDDEN, (int)dip(r, t, 1));
  TEST_ASSERT_EQUAL_UINT32(200, r.ridden());
}

// Few dips, but long ones: too much time under the threshold in a second.
void test_too_much_low_time_in_a_second_restarts() {
  BrownoutRide r;
  uint32_t t = 0;
  int n = 0;
  BodVerdict v = BodVerdict::RIDDEN;
  while (v == BodVerdict::RIDDEN && n < 10) {
    v = dip(r, t, 44);                                   // 45 ms each, under the long limit
    t += 100;
    n++;
  }
  TEST_ASSERT_EQUAL((int)BodVerdict::RESTART_STORM, (int)v);
  TEST_ASSERT_EQUAL(5, n);                               // 5 x 45 = 225 ms >= 200
}

void test_the_hold_covers_the_dip_and_after_it() {
  BrownoutRide r;
  r.dipStart(1000, false);
  TEST_ASSERT_EQUAL_UINT32(BOD_HOLD_MS, r.quietIn(1000));
  TEST_ASSERT_EQUAL_UINT32(BOD_HOLD_MS, r.quietIn(1030));   // still measuring
  r.poll(1002, false);
  TEST_ASSERT_EQUAL_UINT32(BOD_HOLD_MS, r.quietIn(1002));
  TEST_ASSERT_EQUAL_UINT32(BOD_HOLD_MS - 100, r.quietIn(1102));
  TEST_ASSERT_EQUAL_UINT32(0, r.quietIn(1002 + BOD_HOLD_MS));
  TEST_ASSERT_EQUAL_UINT32(0, r.quietIn(1002 + BOD_HOLD_MS + 5000));
}

void test_the_hold_survives_the_clock_wrapping() {
  BrownoutRide r;
  TEST_ASSERT_EQUAL((int)BodVerdict::RIDDEN, (int)dip(r, 0xFFFFFFF0u, 1));
  TEST_ASSERT_TRUE(r.quietIn(5) > 0);
  TEST_ASSERT_EQUAL_UINT32(0, r.quietIn(0xFFFFFFF0u + 2 + BOD_HOLD_MS));
}

void test_abandon_ends_the_dip_uncounted() {
  BrownoutRide r;
  r.dipStart(100, false);
  r.poll(101, true);
  r.abandon();
  TEST_ASSERT_FALSE(r.measuring());
  TEST_ASSERT_EQUAL_UINT32(0, r.ridden());
  TEST_ASSERT_EQUAL_UINT32(0, r.quietIn(102));
  TEST_ASSERT_EQUAL(0, r.takeReport(20000, true, out, sizeof(out)));
}

void test_a_second_start_while_measuring_keeps_the_first() {
  BrownoutRide r;
  r.dipStart(100, false);
  r.dipStart(130, false);
  TEST_ASSERT_EQUAL((int)BodVerdict::RIDDEN, (int)r.poll(140, false));
  TEST_ASSERT_EQUAL_UINT32(40, r.longestMs());
}

void test_report_line_and_its_rate() {
  BrownoutRide r;
  TEST_ASSERT_EQUAL(0, r.takeReport(0, true, out, sizeof(out)));   // nothing yet
  dip(r, 1000, 2);
  TEST_ASSERT_EQUAL(0, r.takeReport(1010, false, out, sizeof(out)));   // nobody to tell: pending
  int n = r.takeReport(1020, true, out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING("[fan] brownout ridden (n=1, ms=3, total=1)", out);
  TEST_ASSERT_EQUAL((int)strlen(out), n);
  dip(r, 2000, 0);
  dip(r, 3000, 5);
  TEST_ASSERT_EQUAL(0, r.takeReport(3100, true, out, sizeof(out)));   // within the gap
  TEST_ASSERT_TRUE(r.takeReport(1020 + BOD_REPORT_GAP_MS, true, out, sizeof(out)) > 0);
  TEST_ASSERT_EQUAL_STRING("[fan] brownout ridden (n=2, ms=6, total=3)", out);
  TEST_ASSERT_EQUAL(0, r.takeReport(1020 + 3 * BOD_REPORT_GAP_MS, true, out, sizeof(out)));   // nothing new
}

void test_report_says_maintenance() {
  BrownoutRide r;
  dip(r, 1000, 1, true);
  dip(r, 1500, 1, false);
  r.takeReport(2000, true, out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING("[fan] brownout ridden (n=2, ms=2, total=2), in maintenance", out);
}

void test_a_short_buffer_keeps_the_dips_pending() {
  BrownoutRide r;
  dip(r, 1000, 1);
  char small[10];
  TEST_ASSERT_EQUAL(-1, r.takeReport(2000, true, small, sizeof(small)));
  TEST_ASSERT_TRUE(r.takeReport(2001, true, out, sizeof(out)) > 0);
  TEST_ASSERT_EQUAL_STRING("[fan] brownout ridden (n=1, ms=2, total=1)", out);
}

void test_the_storm_window_forgets_old_dips() {
  BrownoutRide r;
  uint32_t t = 0;
  for (int i = 0; i < BOD_STORM_DIPS - 1; i++, t += 10) dip(r, t, 1);
  t += BOD_STORM_WINDOW_MS;                              // a quiet second
  for (int i = 0; i < BOD_STORM_DIPS - 1; i++, t += 10) TEST_ASSERT_EQUAL((int)BodVerdict::RIDDEN, (int)dip(r, t, 1));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_nothing_to_measure_is_idle);
  RUN_TEST(test_a_short_dip_is_ridden_and_counted);
  RUN_TEST(test_a_dip_gone_by_the_first_look_counts_one_ms_at_least);
  RUN_TEST(test_still_low_at_the_long_limit_restarts);
  RUN_TEST(test_a_dip_just_under_the_limit_is_ridden);
  RUN_TEST(test_a_late_look_still_sees_the_time);
  RUN_TEST(test_many_dips_in_a_second_restart);
  RUN_TEST(test_spread_dips_are_no_storm);
  RUN_TEST(test_too_much_low_time_in_a_second_restarts);
  RUN_TEST(test_the_hold_covers_the_dip_and_after_it);
  RUN_TEST(test_the_hold_survives_the_clock_wrapping);
  RUN_TEST(test_abandon_ends_the_dip_uncounted);
  RUN_TEST(test_a_second_start_while_measuring_keeps_the_first);
  RUN_TEST(test_report_line_and_its_rate);
  RUN_TEST(test_report_says_maintenance);
  RUN_TEST(test_a_short_buffer_keeps_the_dips_pending);
  RUN_TEST(test_the_storm_window_forgets_old_dips);
  return UNITY_END();
}
