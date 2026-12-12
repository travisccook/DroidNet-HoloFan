#include <unity.h>
#include "MaintStart.h"

using namespace fanlogic;

void setUp() {}
void tearDown() {}

static constexpr uint8_t BOOSTER = 7;                   // a WCB node id
static constexpr uint8_t OTHER_WCB = 3;
static constexpr uint8_t LOCAL = 0;                     // console: print, never send

struct Taken {
  uint8_t profile = 99;
  bool fromMesh = false;
  uint8_t sender = 99;
};

static bool take(MaintDefer& d, uint32_t upMs, Taken& t) { return d.take(upMs, t.profile, t.fromMesh, t.sender); }

void test_nothing_held_at_boot() {
  MaintDefer d;
  Taken t;
  TEST_ASSERT_FALSE(d.held());
  TEST_ASSERT_FALSE(take(d, 0, t));
  TEST_ASSERT_FALSE(take(d, 30000, t));
}

void test_request_after_start_up_runs_now() {
  MaintDefer d;
  Taken t;
  TEST_ASSERT_TRUE(d.request(2, true, BOOSTER, false, 25000));
  TEST_ASSERT_FALSE(d.held());
  TEST_ASSERT_FALSE(take(d, 25005, t));
}

void test_request_at_exactly_20_s_runs_now() {
  MaintDefer d;
  TEST_ASSERT_TRUE(d.request(2, true, BOOSTER, false, MAINT_EARLIEST_MS));
  TEST_ASSERT_FALSE(d.held());
}

void test_early_request_is_held_and_taken_once_at_20_s_with_its_sender() {
  MaintDefer d;
  Taken t;
  TEST_ASSERT_FALSE(d.request(2, true, BOOSTER, false, 9000));
  TEST_ASSERT_TRUE(d.held());
  TEST_ASSERT_EQUAL_UINT8(2, d.heldProfile());
  TEST_ASSERT_EQUAL_UINT32(11, d.dueInS(9000));
  TEST_ASSERT_EQUAL_UINT32(1, d.dueInS(19999));
  TEST_ASSERT_FALSE(take(d, 19999, t));
  TEST_ASSERT_TRUE(d.held());
  TEST_ASSERT_TRUE(take(d, 20000, t));
  TEST_ASSERT_EQUAL_UINT8(2, t.profile);
  TEST_ASSERT_TRUE(t.fromMesh);
  TEST_ASSERT_EQUAL_UINT8(BOOSTER, t.sender);
  TEST_ASSERT_FALSE(d.held());
  TEST_ASSERT_FALSE(take(d, 20005, t));                // once
}

void test_due_in_rounds_up_and_is_at_least_1() {
  MaintDefer d;
  TEST_ASSERT_FALSE(d.request(1, false, LOCAL, false, 0));
  TEST_ASSERT_EQUAL_UINT32(20, d.dueInS(0));
  TEST_ASSERT_EQUAL_UINT32(2, d.dueInS(18000));
  TEST_ASSERT_EQUAL_UINT32(2, d.dueInS(18999));
  TEST_ASSERT_EQUAL_UINT32(1, d.dueInS(19000));
  TEST_ASSERT_EQUAL_UINT32(1, d.dueInS(19001));
  TEST_ASSERT_EQUAL_UINT32(1, d.dueInS(20000));        // due: never "in 0 s"
  TEST_ASSERT_EQUAL_UINT32(1, d.dueInS(60000));
}

void test_newer_early_request_replaces_a_held_mesh_request() {
  MaintDefer d;
  Taken t;
  TEST_ASSERT_FALSE(d.request(2, true, BOOSTER, false, 5000));
  TEST_ASSERT_FALSE(d.request(1, true, OTHER_WCB, false, 6000));
  TEST_ASSERT_EQUAL_UINT8(1, d.heldProfile());
  TEST_ASSERT_TRUE(take(d, 20000, t));
  TEST_ASSERT_EQUAL_UINT8(1, t.profile);
  TEST_ASSERT_TRUE(t.fromMesh);
  TEST_ASSERT_EQUAL_UINT8(OTHER_WCB, t.sender);
  TEST_ASSERT_FALSE(take(d, 20005, t));
}

void test_newer_early_request_replaces_a_held_console_request() {
  MaintDefer d;
  Taken t;
  TEST_ASSERT_FALSE(d.request(1, false, LOCAL, false, 3000));
  TEST_ASSERT_FALSE(d.request(2, true, BOOSTER, false, 8000));
  TEST_ASSERT_TRUE(take(d, 20000, t));
  TEST_ASSERT_EQUAL_UINT8(2, t.profile);
  TEST_ASSERT_TRUE(t.fromMesh);
  TEST_ASSERT_EQUAL_UINT8(BOOSTER, t.sender);
}

// Three short power cycles: the owner's explicit way back in. A mesh #HLZX
// during the hold must not turn it into another profile (or a session F3
// would end).
void test_held_power_cycle_request_is_not_replaced() {
  MaintDefer d;
  Taken t;
  TEST_ASSERT_FALSE(d.request(1, false, LOCAL, true, 2000));
  TEST_ASSERT_FALSE(d.request(2, true, BOOSTER, false, 9000));
  TEST_ASSERT_TRUE(d.held());
  TEST_ASSERT_EQUAL_UINT8(1, d.heldProfile());
  TEST_ASSERT_TRUE(take(d, 20000, t));
  TEST_ASSERT_EQUAL_UINT8(1, t.profile);
  TEST_ASSERT_FALSE(t.fromMesh);
  TEST_ASSERT_EQUAL_UINT8(LOCAL, t.sender);
}

void test_power_cycle_request_replaces_a_held_mesh_request() {
  MaintDefer d;
  Taken t;
  TEST_ASSERT_FALSE(d.request(2, true, BOOSTER, false, 1500));
  TEST_ASSERT_FALSE(d.request(1, false, LOCAL, true, 2000));
  TEST_ASSERT_EQUAL_UINT8(1, d.heldProfile());
  TEST_ASSERT_TRUE(take(d, 20000, t));
  TEST_ASSERT_EQUAL_UINT8(1, t.profile);
  TEST_ASSERT_FALSE(t.fromMesh);
}

// A late request that lands between 20 s and the take of a held power-cycle
// request (one mesh-task loop) does not replace it either: it is taken first.
void test_late_request_does_not_drop_a_due_power_cycle_request() {
  MaintDefer d;
  Taken t;
  TEST_ASSERT_FALSE(d.request(1, false, LOCAL, true, 2000));
  TEST_ASSERT_FALSE(d.request(2, true, BOOSTER, false, 20003));
  TEST_ASSERT_TRUE(d.held());
  TEST_ASSERT_EQUAL_UINT8(1, d.heldProfile());
  TEST_ASSERT_TRUE(take(d, 20005, t));
  TEST_ASSERT_EQUAL_UINT8(1, t.profile);
  TEST_ASSERT_FALSE(t.fromMesh);
  TEST_ASSERT_TRUE(d.request(2, true, BOOSTER, false, 20010));   // after the take: runs (and is refused as busy)
}

void test_late_request_drops_an_early_one() {
  MaintDefer d;
  Taken t;
  TEST_ASSERT_FALSE(d.request(2, true, BOOSTER, false, 5000));
  TEST_ASSERT_TRUE(d.request(1, false, LOCAL, false, 21000));
  TEST_ASSERT_FALSE(d.held());
  TEST_ASSERT_FALSE(take(d, 21005, t));                // never entered twice
}

// nowMs() is a 32-bit millisecond uptime: it wraps every ~49.7 days. The
// start-up hold is once per boot.
void test_start_up_is_a_one_time_latch_through_a_wrap() {
  MaintDefer d;
  TEST_ASSERT_TRUE(d.request(2, true, BOOSTER, false, 25000));
  TEST_ASSERT_TRUE(d.request(2, true, BOOSTER, false, 5));
  TEST_ASSERT_FALSE(d.held());
}

// The mesh task calls take() every loop, held or not: that is what latches
// the end of start-up when no request came before the wrap.
void test_take_with_nothing_held_latches_start_up() {
  MaintDefer d;
  Taken t;
  TEST_ASSERT_FALSE(take(d, 20000, t));
  TEST_ASSERT_TRUE(d.request(1, false, LOCAL, false, 5));
  TEST_ASSERT_FALSE(d.held());
}

void test_take_before_start_up_ends_does_not_latch() {
  MaintDefer d;
  Taken t;
  TEST_ASSERT_FALSE(take(d, 19999, t));
  TEST_ASSERT_FALSE(d.request(1, false, LOCAL, false, 19999));
  TEST_ASSERT_TRUE(d.held());
}

void test_constants() {
  TEST_ASSERT_EQUAL_UINT32(20000, MAINT_EARLIEST_MS);
  TEST_ASSERT_EQUAL_UINT32(120000, MAINT_NO_CLIENT_MS);
  TEST_ASSERT_EQUAL_UINT32(600000, MAINT_IDLE_MS);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_nothing_held_at_boot);
  RUN_TEST(test_request_after_start_up_runs_now);
  RUN_TEST(test_request_at_exactly_20_s_runs_now);
  RUN_TEST(test_early_request_is_held_and_taken_once_at_20_s_with_its_sender);
  RUN_TEST(test_due_in_rounds_up_and_is_at_least_1);
  RUN_TEST(test_newer_early_request_replaces_a_held_mesh_request);
  RUN_TEST(test_newer_early_request_replaces_a_held_console_request);
  RUN_TEST(test_held_power_cycle_request_is_not_replaced);
  RUN_TEST(test_power_cycle_request_replaces_a_held_mesh_request);
  RUN_TEST(test_late_request_does_not_drop_a_due_power_cycle_request);
  RUN_TEST(test_late_request_drops_an_early_one);
  RUN_TEST(test_start_up_is_a_one_time_latch_through_a_wrap);
  RUN_TEST(test_take_with_nothing_held_latches_start_up);
  RUN_TEST(test_take_before_start_up_ends_does_not_latch);
  RUN_TEST(test_constants);
  return UNITY_END();
}
