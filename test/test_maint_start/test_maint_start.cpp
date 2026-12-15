#include <unity.h>
#include <string.h>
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

// ---- F3: a mesh-entered session nobody uses goes back to the mesh ----

static constexpr uint32_t SERVE = 50000;               // the fan got its IP and the server started

// A session a WCB started, serving, nothing connected yet, at its start.
static MaintLeaveIn serving() {
  MaintLeaveIn in;
  in.serving = true;
  in.fromMesh = true;
  in.uploadActive = false;
  in.requestBusy = false;
  in.opensSinceServe = 0;
  in.servingSince = SERVE;
  in.lastOpen = 0;
  in.lastBusy = SERVE;
  in.now = SERVE;
  return in;
}

static int leave(const MaintLeaveIn& in) { return (int)maintLeave(in); }

void test_leave_none_at_the_start() {
  TEST_ASSERT_EQUAL((int)MaintLeave::NONE, leave(serving()));
}

void test_no_client_within_120_s_returns() {
  MaintLeaveIn in = serving();
  in.now = SERVE + MAINT_NO_CLIENT_MS - 1;
  TEST_ASSERT_EQUAL((int)MaintLeave::NONE, leave(in));
  in.now = SERVE + MAINT_NO_CLIENT_MS;
  TEST_ASSERT_EQUAL((int)MaintLeave::NO_CLIENT, leave(in));
}

// The dangerous direction: a Sync that has found the fan must not lose it
// at 120 s.
void test_a_client_that_connected_keeps_the_session_past_120_s() {
  MaintLeaveIn in = serving();
  in.opensSinceServe = 1;
  in.lastOpen = SERVE + 10000;
  in.now = SERVE + 180000;
  TEST_ASSERT_EQUAL((int)MaintLeave::NONE, leave(in));
}

void test_no_new_connection_for_10_min_returns() {
  MaintLeaveIn in = serving();
  in.opensSinceServe = 3;
  in.lastOpen = SERVE + 30000;
  in.now = in.lastOpen + MAINT_IDLE_MS - 1;
  TEST_ASSERT_EQUAL((int)MaintLeave::NONE, leave(in));
  in.now = in.lastOpen + MAINT_IDLE_MS;
  TEST_ASSERT_EQUAL((int)MaintLeave::IDLE, leave(in));
}

void test_not_serving_never_returns() {
  MaintLeaveIn in = serving();
  in.serving = false;                                  // joining, a failed server start, or on the mesh
  in.now = SERVE + 3600000;
  TEST_ASSERT_EQUAL((int)MaintLeave::NONE, leave(in));
  in.opensSinceServe = 1;
  in.lastOpen = SERVE;
  TEST_ASSERT_EQUAL((int)MaintLeave::NONE, leave(in));
}

// The console ("mesh maint", "hl #HLZX") and three power cycles: no limit.
void test_a_session_the_fan_started_itself_never_returns() {
  MaintLeaveIn in = serving();
  in.fromMesh = false;
  in.now = SERVE + 3600000;
  TEST_ASSERT_EQUAL((int)MaintLeave::NONE, leave(in));
  in.opensSinceServe = 1;
  in.lastOpen = SERVE;
  TEST_ASSERT_EQUAL((int)MaintLeave::NONE, leave(in));
}

void test_an_upload_session_holds_it() {
  MaintLeaveIn in = serving();
  in.uploadActive = true;
  in.now = SERVE + MAINT_NO_CLIENT_MS;
  TEST_ASSERT_EQUAL((int)MaintLeave::NONE, leave(in));
  in.opensSinceServe = 2;
  in.lastOpen = SERVE + 1000;
  in.now = in.lastOpen + MAINT_IDLE_MS + 60000;
  TEST_ASSERT_EQUAL((int)MaintLeave::NONE, leave(in));
}

// An OTA (or a clip PUT) is one request on one connection, however long.
void test_a_request_being_received_holds_it() {
  MaintLeaveIn in = serving();
  in.requestBusy = true;
  in.opensSinceServe = 1;
  in.lastOpen = SERVE + 1000;
  in.now = in.lastOpen + MAINT_IDLE_MS + 60000;
  TEST_ASSERT_EQUAL((int)MaintLeave::NONE, leave(in));
}

// DroidNet sends an upload's chunks on one kept-alive connection: an upload
// longer than 10 min opens nothing new. The idle time counts from its end,
// so the session does not end the moment the upload does, before the
// client's next call.
void test_idle_counts_from_the_end_of_an_upload_or_request() {
  MaintLeaveIn in = serving();
  in.opensSinceServe = 2;
  in.lastOpen = SERVE + 5000;
  in.lastBusy = SERVE + 905000;                        // a 15-minute upload just ended
  in.now = in.lastBusy + 5;
  TEST_ASSERT_EQUAL((int)MaintLeave::NONE, leave(in));
  in.now = in.lastBusy + MAINT_IDLE_MS - 1;
  TEST_ASSERT_EQUAL((int)MaintLeave::NONE, leave(in));
  in.now = in.lastBusy + MAINT_IDLE_MS;
  TEST_ASSERT_EQUAL((int)MaintLeave::IDLE, leave(in));
}

// ... and a new connection after the upload counts from itself.
void test_idle_counts_from_the_later_of_open_and_busy() {
  MaintLeaveIn in = serving();
  in.opensSinceServe = 4;
  in.lastBusy = SERVE + 100000;
  in.lastOpen = SERVE + 200000;
  in.now = in.lastOpen + MAINT_IDLE_MS - 1;
  TEST_ASSERT_EQUAL((int)MaintLeave::NONE, leave(in));
  in.now = in.lastOpen + MAINT_IDLE_MS;
  TEST_ASSERT_EQUAL((int)MaintLeave::IDLE, leave(in));
}

// nowMs() is a 32-bit millisecond uptime: unsigned differences throughout.
void test_no_client_across_the_uptime_wrap() {
  MaintLeaveIn in = serving();
  in.servingSince = 0xFFFFF000u;
  in.lastBusy = in.servingSince;
  in.now = in.servingSince + MAINT_NO_CLIENT_MS - 1;   // wrapped past 0
  TEST_ASSERT_EQUAL((int)MaintLeave::NONE, leave(in));
  in.now = in.servingSince + MAINT_NO_CLIENT_MS;
  TEST_ASSERT_EQUAL((int)MaintLeave::NO_CLIENT, leave(in));
}

void test_idle_across_the_uptime_wrap() {
  MaintLeaveIn in = serving();
  in.servingSince = 0xFFFFF000u;
  in.lastBusy = in.servingSince;
  in.opensSinceServe = 1;
  in.lastOpen = 0xFFFFFF00u;
  in.now = in.lastOpen + MAINT_IDLE_MS - 1;
  TEST_ASSERT_EQUAL((int)MaintLeave::NONE, leave(in));
  in.now = in.lastOpen + MAINT_IDLE_MS;
  TEST_ASSERT_EQUAL((int)MaintLeave::IDLE, leave(in));
}

// DroidNet reads these lines (any line containing "returning to mesh"):
// the exact text is part of the contract.
void test_return_lines() {
  TEST_ASSERT_EQUAL_STRING("[maint] returning to mesh", maintReturnLine(MaintLeave::NONE));
  TEST_ASSERT_EQUAL_STRING("[maint] returning to mesh (no client came within 120 s)",
                           maintReturnLine(MaintLeave::NO_CLIENT));
  TEST_ASSERT_EQUAL_STRING("[maint] returning to mesh (no request for 10 min)", maintReturnLine(MaintLeave::IDLE));
  TEST_ASSERT_NOT_NULL(strstr(maintReturnLine(MaintLeave::NO_CLIENT), "returning to mesh"));
  TEST_ASSERT_NOT_NULL(strstr(maintReturnLine(MaintLeave::IDLE), "returning to mesh"));
}

void test_constants() {
  TEST_ASSERT_EQUAL_UINT32(20000, MAINT_EARLIEST_MS);
  TEST_ASSERT_EQUAL_UINT32(120000, MAINT_NO_CLIENT_MS);
  TEST_ASSERT_EQUAL_UINT32(600000, MAINT_IDLE_MS);
}

// 0.9.28: the card reread a clip lease owes waits for the return to the mesh
// (a reread right after an upload held the MCU link past DroidNet's 5 s wait
// for GET /api/clips); owed once however many leases changed the card.
static void test_lease_reread_waits_for_the_mesh() {
  fanlogic::LeaseReread r;
  TEST_ASSERT_FALSE(r.takeAtReturn());          // nothing leased: nothing owed
  r.leaseEnded(false);
  TEST_ASSERT_FALSE(r.takeAtReturn());          // a lease that changed nothing
  r.leaseEnded(true);
  r.leaseEnded(false);
  r.leaseEnded(true);
  TEST_ASSERT_TRUE(r.takeAtReturn());           // owed once
  TEST_ASSERT_FALSE(r.takeAtReturn());          // and taken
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
  RUN_TEST(test_leave_none_at_the_start);
  RUN_TEST(test_no_client_within_120_s_returns);
  RUN_TEST(test_a_client_that_connected_keeps_the_session_past_120_s);
  RUN_TEST(test_no_new_connection_for_10_min_returns);
  RUN_TEST(test_not_serving_never_returns);
  RUN_TEST(test_a_session_the_fan_started_itself_never_returns);
  RUN_TEST(test_an_upload_session_holds_it);
  RUN_TEST(test_a_request_being_received_holds_it);
  RUN_TEST(test_idle_counts_from_the_end_of_an_upload_or_request);
  RUN_TEST(test_idle_counts_from_the_later_of_open_and_busy);
  RUN_TEST(test_no_client_across_the_uptime_wrap);
  RUN_TEST(test_idle_across_the_uptime_wrap);
  RUN_TEST(test_return_lines);
  RUN_TEST(test_constants);
  RUN_TEST(test_lease_reread_waits_for_the_mesh);
  return UNITY_END();
}
