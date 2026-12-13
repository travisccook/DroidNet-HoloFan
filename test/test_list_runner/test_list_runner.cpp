#include <unity.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <type_traits>
#include <vector>
#include "ClipList.h"
#include "FakeTimedMcu.h"
#include "FanController.h"
#include "ListMailbox.h"
#include "ListRecord.h"
#include "ListReport.h"
#include "ListRunner.h"

using namespace fanlogic;
using holofan::Cmd;
using holofan::CmdType;
using holofan::ListRequest;

static_assert(std::is_trivially_default_constructible<ListRunner>::value, "a static runner lands in .bss");

static FakeTimedMcu* g_mcu = nullptr;
static uint32_t fakeNow() { return g_mcu->now; }

// The mailbox's lock: never taken twice at once.
static int g_lockDepth = 0;
static void fakeTake() {
  TEST_ASSERT_EQUAL_MESSAGE(0, g_lockDepth, "the list lock is never nested");
  g_lockDepth++;
}
static void fakeGive() { g_lockDepth--; }
static const ListLock FakeLock{fakeTake, fakeGive};

void setUp() { g_lockDepth = 0; }
void tearDown() { TEST_ASSERT_EQUAL(0, g_lockDepth); }

// 21 for 4400 ms, 16 for 9400 ms, 10 for 2400 ms: id bbcf7e57.
static const char* const L3 = "#HLFH60210100160200100060";

// A fan, its MCU, the list record, the mailbox and the runner, as the MCU
// task has them. loopFor is the MCU task's loop, and it sends the ring's
// reports as the mesh task does: reports() is every line reported so far.
struct Rig {
  FakeTimedMcu mcu;
  FanController fan{mcu};
  ListRecord rec{};
  ListMailbox box{};
  ListRunner run{};
  std::vector<std::string> log;

  Rig() {
    g_mcu = &mcu;
    box.attach(&rec, FakeLock);
    run.attach(&mcu, &fan, &box, fakeNow);
    fan.setClock(fakeNow);
    fan.begin(mcu.now);
    mcu.sent.clear();   // begin's own get_setting, s and get_playinfo never count
  }
  uint32_t put(const char* line, uint8_t sender = 7) {
    ListRequest req{};
    TEST_ASSERT_TRUE(holofan::parseListStart(line, req));
    return box.put(req, sender, mcu.now).gen;
  }
  void start(const char* line, uint8_t sender = 7) { run.take(put(line, sender), false); }
  void pump() {
    ListReport r{};
    uint8_t slots[holofan::LIST_FAN_MAX];
    int n = 0;
    while (box.peekReport(r, slots, n)) {
      char out[161];
      TEST_ASSERT_TRUE(formatListReport(r, slots, n, out, sizeof(out)) > 0);
      log.push_back(out);
      box.popReport();
    }
  }
  void loopFor(uint32_t ms) {
    const uint32_t end = mcu.now + ms;
    while ((int32_t)(mcu.now - end) < 0) {
      run.tick();
      fan.poll(mcu.now, run.pollAllow(mcu.now));
      pump();
      const uint32_t w = run.waitMs(mcu.now);
      mcu.now += w > 0 ? w : 1;
    }
  }
  std::vector<std::string> reports() {
    pump();
    return log;
  }
};

// "NN-" + 56 x 'a' + ".bin" (63 characters) for NN = 00 to 08, one per line.
static std::string nineLongNames() {
  std::string s;
  for (int i = 0; i < 9; i++) {
    char nn[4];
    snprintf(nn, sizeof(nn), "%02d", i);
    s += std::string(nn) + "-" + std::string(56, 'a') + ".bin\n";
  }
  return s;
}

void test_start_reports_started_then_changes_then_loop_one() {
  Rig r; r.start("#HLFH60210120"); r.loopFor(100);
  auto rep = r.reports();
  TEST_ASSERT_EQUAL_STRING("[list] started id=453b048a n=1 e=60 skip=-", rep.at(0).c_str());
  TEST_ASSERT_EQUAL_STRING("[list] clip id=453b048a pos=1/1 lap=1 slot=21 try=1 conf=reply ms=168 late=0",
                           rep.at(1).c_str());
  TEST_ASSERT_EQUAL(1, r.mcu.count("s\n")); TEST_ASSERT_EQUAL(1, r.mcu.count("i\n"));
  const Sent& t = r.mcu.first("t 21-Imperial.bin\n");
  TEST_ASSERT_TRUE(t.drained);
  TEST_ASSERT_TRUE(r.mcu.first("i\n").at >= t.at + 168 + ACT_SETTLE_QUIET_MS);   // after the change settled
}
void test_loop_one_sent_once_whatever_the_status_says() {
  Rig r; r.start(L3); r.loopFor(40000);                    // setting already says "one"
  TEST_ASSERT_EQUAL(1, r.mcu.count("i\n"));
}
void test_second_read_finds_a_slot_after_a_gap() {
  Rig r; r.mcu.listing = "21-Imperial.bin\n"; r.mcu.listingLate = "16-Cantina.bin\n"; r.mcu.listingGapMs = 600;
  r.start("#HLFH60210100160200"); r.loopFor(100);
  TEST_ASSERT_EQUAL(2, r.mcu.count("s\n"));
  TEST_ASSERT_EQUAL_STRING("[list] started id=272b5105 n=2 e=60 skip=-", r.reports().at(0).c_str());
}
void test_slot_missing_from_both_reads_is_skipped() {
  Rig r; r.mcu.listing = "21-Imperial.bin\n";
  r.start("#HLFH60210100160200"); r.loopFor(100);
  TEST_ASSERT_EQUAL_STRING("[list] started id=272b5105 n=1 e=60 skip=16", r.reports().at(0).c_str());
}
void test_refusals_timeout_noslot_names_busy() {
  Rig a; a.mcu.listing = ""; a.mcu.listingLate = ""; a.start("#HLFH60210120"); a.loopFor(100);   // no answer
  TEST_ASSERT_EQUAL_STRING("[list] refused id=453b048a why=timeout", a.reports().at(0).c_str());
  Rig b; b.mcu.listing = "15-Holo.bin\n"; b.start("#HLFH60210120"); b.loopFor(100);
  TEST_ASSERT_EQUAL_STRING("[list] refused id=453b048a why=noslot", b.reports().at(0).c_str());
  Rig c; c.mcu.listing = nineLongNames();                  // 9 names of 63 characters, slots 00-08
  c.start("#HLFH60000100010100020100030100040100050100060100070100080100"); c.loopFor(100);
  TEST_ASSERT_EQUAL_STRING("[list] refused id=5212ec6a why=names", c.reports().at(0).c_str());
  Rig d; d.mcu.listing = nineLongNames();
  d.start("#HLFH60000100010100020100030100040100050100060100070100"); d.loopFor(100);   // 8 x 64 = 512
  TEST_ASSERT_EQUAL_STRING("[list] started id=6ee24272 n=8 e=60 skip=-", d.reports().at(0).c_str());
  Rig e; uint32_t g = e.put("#HLFH60210120"); e.run.take(g, true); e.loopFor(100);
  TEST_ASSERT_EQUAL_STRING("[list] refused id=453b048a why=busy", e.reports().at(0).c_str());
  TEST_ASSERT_EQUAL(0, e.mcu.count("s\n"));
  for (Rig* x : {&a, &b, &c, &e}) TEST_ASSERT_EQUAL(0, x->mcu.count("t 21-Imperial.bin\n"));
}
void test_not_ready_waits_then_starts_without_a_second_waiting() {
  Rig r; r.mcu.silent = true; r.fan.begin(r.mcu.now);      // NOMCU; its next retry NOMCU_RETRY_MS (10 s) on
  r.loopFor(2000); r.start("#HLFH60210120"); r.loopFor(3000);
  TEST_ASSERT_EQUAL(0, r.mcu.count("s\n"));
  r.mcu.silent = false; r.loopFor(6000);                   // the retry, 8 s after the start, finds it READY
  auto rep = r.reports();
  TEST_ASSERT_EQUAL_STRING("[list] started id=453b048a n=1 e=60 skip=-", rep.at(0).c_str());
  for (auto& l : rep) TEST_ASSERT_NULL(strstr(l.c_str(), "waiting"));
}
void test_not_ready_for_10_s_refused_nomcu() {
  Rig r; r.mcu.silent = true; r.fan.begin(r.mcu.now);
  r.start("#HLFH60210120"); r.loopFor(10500);
  TEST_ASSERT_EQUAL_STRING("[list] refused id=453b048a why=nomcu", r.reports().at(0).c_str());
  TEST_ASSERT_EQUAL(0, r.mcu.count("s\n"));
}
void test_an_older_generation_does_nothing() {
  Rig r; uint32_t g1 = r.put(L3); uint32_t g2 = r.put("#HLFH60210120");
  r.run.take(g1, false); r.loopFor(100);
  TEST_ASSERT_EQUAL(0, r.mcu.count("s\n"));
  r.run.take(g2, false); r.loopFor(100);
  TEST_ASSERT_EQUAL(1, r.mcu.count("s\n"));
}

// The interface's small pieces that Tasks 8-11 build on.
void test_work_kinds_rooms_and_own_play_lines() {
  TEST_ASSERT_EQUAL((int)ListWork::RAW, (int)listWorkForRaw("get_setting"));
  TEST_ASSERT_EQUAL((int)ListWork::RAW, (int)listWorkForRaw("get_playinfo\n"));
  TEST_ASSERT_EQUAL((int)ListWork::LONG, (int)listWorkForRaw("s"));
  TEST_ASSERT_EQUAL((int)ListWork::LONG, (int)listWorkForRaw("  md5 21-Imperial.bin"));
  TEST_ASSERT_EQUAL((int)ListWork::ACTION, (int)listWorkForRaw("m 2"));
  TEST_ASSERT_EQUAL((int)ListWork::ACTION, (int)listWorkForRaw("get_settings"));
  TEST_ASSERT_EQUAL((int)ListWork::LONG, (int)listWorkForCmd(Cmd(CmdType::BLUETOOTH, 0)));
  TEST_ASSERT_EQUAL((int)ListWork::LONG, (int)listWorkForCmd(Cmd(CmdType::CATALOG_REFRESH, 0)));
  TEST_ASSERT_EQUAL((int)ListWork::LONG, (int)listWorkForCmd(Cmd(CmdType::PLAY_SLOT, 21)));
  TEST_ASSERT_EQUAL((int)ListWork::ACTION, (int)listWorkForCmd(Cmd(CmdType::VOLUME, 2)));
  TEST_ASSERT_EQUAL(300, listRoomMs(ListWork::BEAT));
  TEST_ASSERT_EQUAL(800, listRoomMs(ListWork::ACTION));
  TEST_ASSERT_EQUAL(1500, listRoomMs(ListWork::PLAYINFO));
  TEST_ASSERT_EQUAL(1600, listRoomMs(ListWork::SETTINGS));
  TEST_ASSERT_EQUAL(2400, listRoomMs(ListWork::RAW));
  TEST_ASSERT_EQUAL(4500, listRoomMs(ListWork::LONG));
  int own = 1;
  TEST_ASSERT_FALSE(dropOwnPlayLine("mculog:busy", own)); TEST_ASSERT_EQUAL(1, own);
  TEST_ASSERT_TRUE(dropOwnPlayLine("mculog:play file.", own)); TEST_ASSERT_EQUAL(0, own);
  TEST_ASSERT_FALSE(dropOwnPlayLine("mculog:play file.", own)); TEST_ASSERT_EQUAL(0, own);
}
void test_own_plays_counted_and_maintenance_ends_the_list() {
  Rig r; r.start("#HLFH60210120"); r.loopFor(100);
  TEST_ASSERT_EQUAL(1, r.run.takeOwnPlays());
  TEST_ASSERT_EQUAL(0, r.run.takeOwnPlays());
  TEST_ASSERT_TRUE(r.run.endForMaintenance());
  TEST_ASSERT_EQUAL_STRING("[list] ended id=453b048a why=maintenance pos=1/1 lap=1", r.reports().back().c_str());
  TEST_ASSERT_FALSE(r.run.endForMaintenance());
}

// Task 8: every change, its confirm, the resend and the PlayInfo check, and
// the timing from the confirmed send.
void test_changes_follow_the_confirmed_sends_over_two_laps() {
  // Two laps from the start: lap 3's first change is due two laps after entry 1's send, which the name capture
  // puts after the start, so it never falls inside the window.
  Rig r; r.start(L3); r.loopFor(2 * (4400 + 9400 + 2400));
  auto t21 = r.mcu.times("t 21-Imperial.bin\n"), t16 = r.mcu.times("t 16-Cantina.bin\n"),
       t10 = r.mcu.times("t 10-Logo.bin\n");
  TEST_ASSERT_EQUAL_UINT32(t21[0] + 4400, t16[0]); TEST_ASSERT_EQUAL_UINT32(t16[0] + 9400, t10[0]);
  TEST_ASSERT_EQUAL_UINT32(t10[0] + 2400, t21[1]); TEST_ASSERT_EQUAL_UINT32(t21[1] + 4400, t16[1]);
  TEST_ASSERT_NOT_NULL(strstr(r.reports().back().c_str(), "lap=2"));
}
void test_reply_at_260_ms_counts_as_try_1() {
  Rig r; r.mcu.tReply = {168, 260}; r.start(L3); r.loopFor(4400 + 1500);
  TEST_ASSERT_EQUAL(1, r.mcu.count("t 16-Cantina.bin\n"));
  TEST_ASSERT_NOT_NULL(strstr(r.reports().back().c_str(), "pos=2/3 lap=1 slot=16 try=1 conf=reply ms=260"));
}
void test_silent_mcu_gets_one_resend_without_a_drain() {
  Rig r; r.mcu.tReply = {168, -1, 150}; r.start(L3); r.loopFor(4400 + 1500);
  auto s = r.mcu.sent; std::vector<Sent> t16;
  for (auto& x : s) if (x.line == "t 16-Cantina.bin\n") t16.push_back(x);
  TEST_ASSERT_EQUAL(2, (int)t16.size());
  TEST_ASSERT_TRUE(t16[0].drained); TEST_ASSERT_FALSE(t16[1].drained);
  TEST_ASSERT_EQUAL_UINT32(t16[0].at + LIST_CONFIRM_MS + LIST_CONFIRM_LATE_MS, t16[1].at);
  TEST_ASSERT_NOT_NULL(strstr(r.reports().back().c_str(), "try=2 conf=reply ms=150"));
  r.loopFor(9400);
  TEST_ASSERT_EQUAL_UINT32(t16[0].at + 9400, r.mcu.times("t 10-Logo.bin\n").at(0));   // from the first send
}
void test_talking_mcu_gets_no_resend_and_playinfo_decides() {
  Rig r; r.mcu.tReply = {168, -1}; r.mcu.tNoise = {-1, 100}; r.start(L3); r.loopFor(4400 + 2000);
  TEST_ASSERT_EQUAL(1, r.mcu.count("t 16-Cantina.bin\n"));
  TEST_ASSERT_NOT_NULL(strstr(r.reports().back().c_str(), "try=1 conf=playinfo"));
}
void test_unseen_change_is_missed_and_the_next_comes_1_s_later() {
  Rig r; r.mcu.tReply = {168, -1, -1}; r.mcu.followPlays = false; r.start(L3); r.loopFor(4400 + 5000);
  auto rep = r.reports();
  std::string m; for (auto& l : rep) if (l.find("missed") != std::string::npos) m = l;
  TEST_ASSERT_EQUAL_STRING("[list] missed", m.substr(0, 13).c_str());
  TEST_ASSERT_NOT_NULL(strstr(m.c_str(), "pos=2/3 lap=1 slot=16"));
  TEST_ASSERT_EQUAL(ListState::PLAYING, r.box.state());   // entry 1 still plays
  uint32_t s16 = r.mcu.first("t 16-Cantina.bin\n").at, pi = 0;
  for (uint32_t a : r.mcu.times("get_playinfo\n")) if (a > s16) { pi = a; break; }   // the change's own read
  TEST_ASSERT_EQUAL_UINT32(pi + FakeTimedMcu::PLAYINFO_REPLY_MS + LIST_FAIL_GAP_MS,
                           r.mcu.times("t 10-Logo.bin\n").at(0));
}
void test_three_misses_in_a_row_end_failed() {
  // PlayInfo keeps naming 21-Imperial.bin, so 16, 10 and 15 are missed in a row. L3 would not do: its lap 2
  // comes back to 21 after two misses, PlayInfo confirms it, and the miss count starts again.
  Rig r; r.mcu.tReply = {168, -1, -1, -1, -1, -1, -1}; r.mcu.followPlays = false;
  r.start("#HLFH60210100160200100060150100"); r.loopFor(4400 + 3 * 6000);   // L3 plus 15 for 4400 ms
  TEST_ASSERT_EQUAL_STRING("[list] ended id=8b74ba44 why=failed pos=1/4 lap=1", r.reports().back().c_str());
  TEST_ASSERT_EQUAL(ListState::IDLE, r.box.state());
}
void test_starting_until_a_list_clip_is_confirmed() {
  Rig r; r.mcu.tReply = {-1, -1}; r.mcu.followPlays = false;
  r.mcu.playinfo = "PlayInfo \"15-Holo.bin\" playing 3 20\n";   // not in L3, or PlayInfo would confirm entry 1
  r.start(L3); r.loopFor(100);                                  // entry 1 missed
  TEST_ASSERT_EQUAL(ListState::STARTING, r.box.state());
  uint8_t sl[30]; int n; char o[161];
  formatListReport(r.box.answer(r.mcu.now, 9, sl, n), sl, n, o, sizeof(o));
  TEST_ASSERT_EQUAL_STRING("[list] starting id=bbcf7e57", o);
  r.mcu.followPlays = true; r.loopFor(2500);              // entry 2, 1 s after the miss, confirms
  TEST_ASSERT_EQUAL(ListState::PLAYING, r.box.state());
}
void test_overdue_change_goes_at_once_and_reports_late() {
  Rig r; r.start("#HLFH99210020160020");                   // play_ms 1000 - 990 = 10 for both
  r.loopFor(3000);
  auto t16 = r.mcu.times("t 16-Cantina.bin\n");
  TEST_ASSERT_TRUE(t16.size() >= 1);                       // right after entry 1's settle and its i
  for (auto& l : r.reports()) if (l.find("slot=16") != std::string::npos)
    TEST_ASSERT_NULL(strstr(l.c_str(), " late=0"));
}
void test_one_entry_list_sends_at_every_boundary() {
  Rig r; r.start("#HLFH60210120"); r.loopFor(3 * 5400 + 1500);
  TEST_ASSERT_EQUAL(4, r.mcu.count("t 21-Imperial.bin\n"));
  TEST_ASSERT_NOT_NULL(strstr(r.reports().back().c_str(), "pos=1/1 lap=4"));
}
void test_repeated_slot_uses_its_one_name() {
  Rig r; r.start("#HLFH60210100210100"); r.loopFor(4400 + 1500);
  TEST_ASSERT_EQUAL(2, r.mcu.count("t 21-Imperial.bin\n"));
  TEST_ASSERT_NOT_NULL(strstr(r.reports().back().c_str(), "pos=2/2 lap=1 slot=21"));
}
void test_own_changes_never_unprompted() {
  Rig r; r.start(L3); r.loopFor(2 * 16200); char t[UNPROMPTED_MAX];
  TEST_ASSERT_FALSE(r.fan.takeUnprompted(t, sizeof(t)));
}
void test_record_follows_each_change() {
  Rig r; r.start(L3); r.loopFor(4400 + 1500);
  TEST_ASSERT_TRUE(listRecordValid(r.rec));
  TEST_ASSERT_EQUAL(1, r.rec.cur); TEST_ASSERT_EQUAL(1, r.rec.lap); TEST_ASSERT_EQUAL(2, r.rec.next);
  TEST_ASSERT_EQUAL(9999, listClampMs(10000)); TEST_ASSERT_EQUAL(42, listClampMs(42));
}
void test_own_plays_counted_for_the_mirror() {
  Rig r; r.mcu.tReply = {168, -1, 150}; r.start(L3); r.loopFor(100);
  TEST_ASSERT_EQUAL(1, r.run.takeOwnPlays()); TEST_ASSERT_EQUAL(0, r.run.takeOwnPlays());
  r.loopFor(4400 + 1500);
  TEST_ASSERT_EQUAL(2, r.run.takeOwnPlays());
}
// A change only PlayInfo confirmed is the fan's own too (FL§5.6), even after a clip that played longer than the
// controller's 5 s expect window: entry 3 comes 9.4 s after entry 2's confirmed send.
void test_playinfo_confirm_after_a_long_clip_never_unprompted() {
  Rig r; r.mcu.tReply = {168, 168, -1}; r.mcu.tNoise = {-1, -1, 100}; r.start(L3);
  r.loopFor(4400 + 9400 + 2000);
  TEST_ASSERT_NOT_NULL(strstr(r.reports().back().c_str(), "pos=3/3 lap=1 slot=10 try=1 conf=playinfo"));
  char t[UNPROMPTED_MAX] = {0};
  TEST_ASSERT_FALSE_MESSAGE(r.fan.takeUnprompted(t, sizeof(t)), t);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_start_reports_started_then_changes_then_loop_one);
  RUN_TEST(test_loop_one_sent_once_whatever_the_status_says);
  RUN_TEST(test_second_read_finds_a_slot_after_a_gap);
  RUN_TEST(test_slot_missing_from_both_reads_is_skipped);
  RUN_TEST(test_refusals_timeout_noslot_names_busy);
  RUN_TEST(test_not_ready_waits_then_starts_without_a_second_waiting);
  RUN_TEST(test_not_ready_for_10_s_refused_nomcu);
  RUN_TEST(test_an_older_generation_does_nothing);
  RUN_TEST(test_work_kinds_rooms_and_own_play_lines);
  RUN_TEST(test_own_plays_counted_and_maintenance_ends_the_list);
  RUN_TEST(test_changes_follow_the_confirmed_sends_over_two_laps);
  RUN_TEST(test_reply_at_260_ms_counts_as_try_1);
  RUN_TEST(test_silent_mcu_gets_one_resend_without_a_drain);
  RUN_TEST(test_talking_mcu_gets_no_resend_and_playinfo_decides);
  RUN_TEST(test_unseen_change_is_missed_and_the_next_comes_1_s_later);
  RUN_TEST(test_three_misses_in_a_row_end_failed);
  RUN_TEST(test_starting_until_a_list_clip_is_confirmed);
  RUN_TEST(test_overdue_change_goes_at_once_and_reports_late);
  RUN_TEST(test_one_entry_list_sends_at_every_boundary);
  RUN_TEST(test_repeated_slot_uses_its_one_name);
  RUN_TEST(test_own_changes_never_unprompted);
  RUN_TEST(test_record_follows_each_change);
  RUN_TEST(test_own_plays_counted_for_the_mirror);
  RUN_TEST(test_playinfo_confirm_after_a_long_clip_never_unprompted);
  return UNITY_END();
}
