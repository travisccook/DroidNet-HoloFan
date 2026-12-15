#include <unity.h>
#include <stdio.h>
#include <stdlib.h>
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
using holofan::FanState;
using holofan::ListRequest;
using holofan::ListWhy;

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
      fan.poll(mcu.now, &ListRunner::pollGate, &run);
      pump();
      const uint32_t w = run.waitMs(mcu.now);
      mcu.now += w > 0 ? w : 1;
    }
  }
  std::vector<std::string> reports() {
    pump();
    return log;
  }
  // The MCU task's loop until `at` (it may run a little past it).
  void runTo(uint32_t at) {
    if ((int32_t)(at - mcu.now) > 0) loopFor(at - mcu.now);
  }
  // One PlayInfo reading now, as a poll's would be, answered with `reply`.
  void reading(const char* reply) {
    mcu.playinfoNext.push_back(reply);
    PlayInfo p;
    fan.readPlay(p, false, nullptr);
  }
  bool ended() {
    for (auto& l : reports())
      if (l.find("[list] ended") == 0) return true;
    return false;
  }
  // L3 from before an ESP reset: its entries, a pool of all three names and the position, sealed, and the
  // mailbox attached to it again, as a boot does.
  void seal(uint8_t cur, uint16_t lap, uint8_t next, uint16_t nextLap, uint8_t starter = 7) {
    ListRequest req{};
    TEST_ASSERT_TRUE(holofan::parseListStart(L3, req));
    memset(&rec, 0, sizeof(rec));
    rec.id = req.id;
    rec.starter = starter;
    rec.early = req.early;
    rec.count = req.count;
    memcpy(rec.slot, req.slot, sizeof(rec.slot));
    memcpy(rec.frames, req.frames, sizeof(rec.frames));
    static const char pool[] = "21-Imperial.bin\0" "16-Cantina.bin\0" "10-Logo.bin";
    memcpy(rec.names, pool, sizeof(pool));
    rec.cur = cur;
    rec.lap = lap;
    rec.next = next;
    rec.nextLap = nextLap;
    listRecordSeal(rec);
    TEST_ASSERT_TRUE(listRecordValid(rec));
    box.attach(&rec, FakeLock);
  }
};

// Another clip than the list's, as PlayInfo names it.
static const char* const P15 = "PlayInfo \"15-Holo.bin\" playing 1 9\n";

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
  TEST_ASSERT_EQUAL((int)ListWork::LONG, (int)listWorkForCmd(Cmd(CmdType::PLAY_INDEX, 3)));   // 0.9.23: reads the listing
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

// C2§5.4: a change no reply confirmed is reported once PlayInfo has answered, before the settle that closes the
// change. Its worst case: no reply and no byte (LIST_CONFIRM_MS + LIST_CONFIRM_LATE_MS), the second t
// (LIST_CONFIRM_MS), an MCU that talks from then on (ACT_SETTLE_MAX_MS) and no PlayInfo answer
// (PLAYINFO_TIMEOUT_MS): the sum of the wait budgets, 3.83 s after the first t on the rig's exact clock (about
// 3.9 s on a fan, with small overruns) however long the MCU goes on talking, inside the ~5 s the Booster's
// LIST_REPORT_GRACE_S rests on. Nothing goes to the MCU until the closing settle has ended.
void test_unconfirmed_change_reported_before_its_closing_settle() {
  Rig r; r.mcu.tReply = {168, -1, -1}; r.mcu.followPlays = false;
  r.mcu.onSend = [&](const std::string& l) {
    if (l != "t 16-Cantina.bin\n" || r.mcu.count(l) != 2) return;
    r.mcu.babble(100, 6000, 100);                            // after the second t the MCU talks for 6 s ...
    r.mcu.playinfoSilent = true;                             // ... and PlayInfo gets no answer
  };
  uint32_t seen = 0;                                         // when entry 2's line is first in the ring
  r.mcu.onCollect = [&]() {
    ListReport rep{};
    uint8_t sl[holofan::LIST_FAN_MAX];
    int n = 0;
    char out[161];
    if (seen == 0 && r.box.peekReport(rep, sl, n) && formatListReport(rep, sl, n, out, sizeof(out)) > 0 &&
        strstr(out, "slot=16")) seen = r.mcu.now;
  };
  r.start(L3); r.loopFor(4400 + 8000);
  const uint32_t s = r.mcu.first("t 16-Cantina.bin\n").at;
  TEST_ASSERT_NOT_EQUAL_MESSAGE(0, seen, "the line waited for the closing settle");
  TEST_ASSERT_EQUAL_UINT32(s + LIST_CONFIRM_MS + LIST_CONFIRM_LATE_MS + LIST_CONFIRM_MS + ACT_SETTLE_MAX_MS +
                               PLAYINFO_TIMEOUT_MS, seen);
  TEST_ASSERT_TRUE(seen - s <= 5000);
  bool found = false;
  for (auto& l : r.reports())
    found = found || l == "[list] missed id=bbcf7e57 pos=2/3 lap=1 slot=16 ms=3550 late=0";
  TEST_ASSERT_TRUE(found);
  uint32_t pi = 0;                                           // the change's own PlayInfo read
  for (uint32_t a : r.mcu.times("get_playinfo\n")) if (a > s) { pi = a; break; }
  const uint32_t quietFrom = s + LIST_CONFIRM_MS + LIST_CONFIRM_LATE_MS + 6000;   // the MCU's last byte
  for (auto& x : r.mcu.sent)
    if (x.at > pi) { TEST_ASSERT_TRUE(x.at >= quietFrom + ACT_SETTLE_QUIET_MS); break; }
}

// Task 9: the hush, a person's command wins, taken and nomcu.
void test_rooms_fit_exactly_at_their_edge() {
  Rig r; r.start(L3); r.loopFor(100);
  uint32_t due = r.mcu.times("t 21-Imperial.bin\n").at(0) + 4400;
  for (ListWork w : {ListWork::BEAT, ListWork::ACTION, ListWork::PLAYINFO, ListWork::SETTINGS, ListWork::RAW,
                     ListWork::LONG}) {
    TEST_ASSERT_TRUE(r.run.mayStart(w, due - listRoomMs(w)));
    TEST_ASSERT_FALSE(r.run.mayStart(w, due - listRoomMs(w) + 1));
  }
  TEST_ASSERT_EQUAL_UINT32(1600, listRoomMs(ListWork::SETTINGS));
  TEST_ASSERT_TRUE(r.run.pollAllow(due - 1600) & POLL_SETTINGS);
  TEST_ASSERT_FALSE(r.run.pollAllow(due - 1599) & POLL_SETTINGS);
}
void test_restore_after_a_lease_waits_for_the_long_room() {   // Review Focus 2, the settings half
  Rig r; r.mcu.now += POLL_MS;                               // the fan's poll is due as the list starts
  r.fan.beginLease(); r.mcu.setting = "setting off one 3 2 164 F-S12\n"; r.fan.endLease(true);   // br 3, vol 2
  TEST_ASSERT_TRUE(r.fan.restorePending());
  r.start("#HLFH60210084160200"); r.loopFor(3600 + 9400 + 1000);   // 21 for 3600 ms, 16 for 9400 ms
  TEST_ASSERT_EQUAL(1, r.mcu.count("m 1\n")); TEST_ASSERT_EQUAL(1, r.mcu.count("k 2\n"));   // the restore ran
  uint32_t m = r.mcu.first("m 1\n").at, read = 0, next = 0;
  for (uint32_t a : r.mcu.times("get_setting\n")) if (a <= m) read = a;          // the read that ran it
  for (auto& x : r.mcu.sent) if (x.line.rfind("t ", 0) == 0 && x.at > m) { next = x.at; break; }
  TEST_ASSERT_TRUE(next - read >= LIST_ROOM_LONG_MS);        // not in the ~2.8 s left after entry 1
  TEST_ASSERT_FALSE(r.fan.restorePending());
}
// FL§5.8, C2§8.3: each part of a poll checks its own room as it is about to start. The 30 s settings read and
// the PlayInfo read fall due together and the settings read just fits. A slow one (get_setting unanswered: its
// 400 ms, then the settle) leaves the PlayInfo read no room: it waits until after the change. One that answers
// at once leaves it room: it runs right after.
void test_each_poll_read_checks_its_own_room() {
  for (bool slow : {true, false}) {
    Rig r; r.start("#HLFH60210712160200"); r.loopFor(100);   // 21 for 35000 ms: the settings read falls due in it
    const uint32_t due = r.mcu.first("t 21-Imperial.bin\n").at + 35000;
    if (slow) r.mcu.setting = "";                            // get_setting goes unanswered
    r.mcu.now = due - LIST_ROOM_SETTINGS_MS;                 // the settings read just fits; the poll is due too
    r.runTo(due + 2000);
    const uint32_t read = r.mcu.first("get_setting\n").at;
    TEST_ASSERT_EQUAL_UINT32(due - LIST_ROOM_SETTINGS_MS, read);
    uint32_t pi = 0;                                         // the poll's PlayInfo read after it
    for (uint32_t a : r.mcu.times("get_playinfo\n")) if (a > read) { pi = a; break; }
    TEST_ASSERT_NOT_EQUAL(0, pi);
    if (slow) TEST_ASSERT_TRUE_MESSAGE(pi > due, "the PlayInfo read went inside the hush");
    else TEST_ASSERT_EQUAL_UINT32(read + FakeTimedMcu::SETTING_REPLY_MS, pi);
    for (uint32_t a : r.mcu.times("get_playinfo\n"))
      if (a < due) TEST_ASSERT_TRUE_MESSAGE(a + LIST_ROOM_PLAYINFO_MS <= due, "a PlayInfo read past its room");
    TEST_ASSERT_EQUAL_UINT32(due, r.mcu.first("t 16-Cantina.bin\n").at);   // the change on time
  }
}
void test_no_list_everything_may_start() {
  Rig r;
  TEST_ASSERT_TRUE(r.run.mayStart(ListWork::LONG, r.mcu.now));
  TEST_ASSERT_EQUAL(POLL_ALL, r.run.pollAllow(r.mcu.now)); TEST_ASSERT_EQUAL_UINT32(50, r.run.waitMs(r.mcu.now));
}
void test_never_bluetooth_during_a_list_and_waits_step_50() {
  Rig r; r.start(L3); r.loopFor(100);
  TEST_ASSERT_EQUAL(0, r.run.pollAllow(r.mcu.now) & POLL_BLE);
  uint32_t due = r.mcu.times("t 21-Imperial.bin\n").at(0) + 4400;
  TEST_ASSERT_EQUAL_UINT32(50, r.run.waitMs(due - 1000)); TEST_ASSERT_EQUAL_UINT32(20, r.run.waitMs(due - 20));
  TEST_ASSERT_EQUAL_UINT32(0, r.run.waitMs(due + 5));
}
void test_beat_runs_after_each_change_with_short_clips() {   // Review Focus 3
  Rig r; r.start("#HLFH99210020160020"); r.loopFor(400);     // play_ms 10
  uint32_t beatDue = r.mcu.now;
  TEST_ASSERT_FALSE(r.run.mayStart(ListWork::BEAT, r.mcu.now));
  r.loopFor(600);                                            // at least one more change finishes
  TEST_ASSERT_TRUE(r.run.beatMay(r.mcu.now, beatDue));
}
void test_work_kinds() {
  TEST_ASSERT_EQUAL(ListWork::RAW, listWorkForRaw("get_setting"));
  TEST_ASSERT_EQUAL(ListWork::RAW, listWorkForRaw("get_playinfo"));
  TEST_ASSERT_EQUAL(ListWork::LONG, listWorkForRaw("s")); TEST_ASSERT_EQUAL(ListWork::LONG, listWorkForRaw("md5 x"));
  TEST_ASSERT_EQUAL(ListWork::ACTION, listWorkForRaw("t 05-A.bin"));
  TEST_ASSERT_EQUAL(ListWork::LONG, listWorkForCmd(Cmd(CmdType::BLUETOOTH, 0)));
  TEST_ASSERT_EQUAL(ListWork::ACTION, listWorkForCmd(Cmd(CmdType::VOLUME, 2)));
}
void test_person_command_mid_change_sends_nothing_more() {   // Review Focus 4
  Rig r; r.mcu.tReply = {168, -1}; r.mcu.tNoise = {-1, -1};
  r.mcu.onSend = [&](const std::string& l) { if (l == "t 16-Cantina.bin\n") r.box.cancel(ListWhy::HLFT); };
  r.start(L3); r.loopFor(4400 + 3000);
  TEST_ASSERT_EQUAL(1, r.mcu.count("t 16-Cantina.bin\n"));    // no resend
  auto rep = r.reports();
  TEST_ASSERT_EQUAL_STRING("[list] ended id=bbcf7e57 why=#HLFT pos=1/3 lap=1", rep.back().c_str());
  for (auto& l : rep) TEST_ASSERT_NULL(strstr(l.c_str(), "slot=16"));
  TEST_ASSERT_FALSE(listRecordValid(r.rec));
  r.loopFor(20000); TEST_ASSERT_EQUAL(0, r.mcu.count("t 10-Logo.bin\n"));
}
void test_person_command_during_entry_1_sends_no_loop_one() { // Review Focus 4
  Rig r;
  r.mcu.onSend = [&](const std::string& l) { if (l == "t 21-Imperial.bin\n") r.box.cancel(ListWhy::HLFLA); };
  r.start(L3); r.loopFor(2000);
  TEST_ASSERT_EQUAL(0, r.mcu.count("i\n"));
}
void test_end_outside_the_hush_stops_the_list() {
  Rig r; r.start(L3); r.loopFor(1000); r.box.cancel(ListWhy::HLFV); r.loopFor(20000);
  TEST_ASSERT_EQUAL(0, r.mcu.count("t 16-Cantina.bin\n"));
}
void test_two_readings_of_another_clip_end_taken() {
  Rig r; r.start("#HLFH60160200"); r.loopFor(1200);         // 16 for 9400 ms
  r.mcu.followPlays = false; r.mcu.playinfo = "PlayInfo \"15-Holo.bin\" playing 1 9\n";
  r.loopFor(7000);
  TEST_ASSERT_EQUAL_STRING("[list] ended id=41ff76ef why=taken pos=1/1 lap=1", r.reports().back().c_str());
  TEST_ASSERT_EQUAL(1, r.mcu.count("t 16-Cantina.bin\n"));
}
void test_a_reading_within_1_s_of_a_change_does_not_count() {
  // PlayInfo names the old clip only for the first 900 ms after each send: the list runs on, no taken
  Rig r; r.mcu.playLagMs = 900; r.start(L3); r.loopFor(2 * (4400 + 9400 + 2400));
  int early = 0;                                             // reads that got the old clip
  uint32_t lastT = 0;
  for (auto& x : r.mcu.sent) {
    if (x.line.rfind("t ", 0) == 0) lastT = x.at;
    else if (x.line == "get_playinfo\n" && lastT != 0 && x.at - lastT < 900) early++;
  }
  TEST_ASSERT_TRUE(early >= 1);                              // the hush held a poll until just after a change
  TEST_ASSERT_FALSE(r.ended());
  TEST_ASSERT_EQUAL(ListState::PLAYING, r.box.state());
  TEST_ASSERT_EQUAL(2, r.mcu.count("t 10-Logo.bin\n"));       // two whole laps
}
void test_doubt_read_at_once_clears_on_agreement() {
  // one disagreeing reading at 2 s into a 9.4 s clip, the next reading agrees: the list runs on and the
  // extra get_playinfo went out right after the first
  Rig r; r.start("#HLFH60160200"); r.loopFor(100);           // 16 for 9400 ms
  const uint32_t t0 = r.mcu.first("t 16-Cantina.bin\n").at;
  TEST_ASSERT_EQUAL(0, r.mcu.count("get_playinfo\n"));
  r.mcu.playinfoNext = {P15};                                // the poll's next read: another clip, once
  r.loopFor(9400);
  auto reads = r.mcu.times("get_playinfo\n");
  TEST_ASSERT_TRUE(reads.size() >= 2);
  TEST_ASSERT_TRUE(reads[0] - t0 >= LIST_READ_AFTER_MS && reads[0] - t0 <= 2500);   // the poll, about 2 s in
  TEST_ASSERT_TRUE(reads[1] - reads[0] <= FakeTimedMcu::PLAYINFO_REPLY_MS + 50);    // the doubt's read, at once
  TEST_ASSERT_EQUAL(2, r.mcu.count("t 16-Cantina.bin\n"));    // the change after 9.4 s went
  TEST_ASSERT_EQUAL_UINT32(t0 + 9400, r.mcu.times("t 16-Cantina.bin\n").at(1));
  TEST_ASSERT_FALSE(r.ended());
}
void test_silent_doubt_read_far_from_the_change_settles_then_taken() {
  // far from the change the doubt's read is a poll's, settle and all; with no answer: taken, no t
  Rig r; r.start("#HLFH60160200"); r.loopFor(100);           // 16 for 9400 ms
  r.runTo(r.mcu.first("t 16-Cantina.bin\n").at + 2000);
  r.reading(P15); r.mcu.playinfoSilent = true;
  const uint32_t at = r.mcu.now; r.run.tick();
  TEST_ASSERT_EQUAL_UINT32(at, r.mcu.times("get_playinfo\n").back());
  TEST_ASSERT_EQUAL_UINT32(at + PLAYINFO_TIMEOUT_MS + QUERY_SETTLE_QUIET_MS, r.mcu.now);
  TEST_ASSERT_EQUAL_STRING("[list] ended id=41ff76ef why=taken pos=1/1 lap=1", r.reports().back().c_str());
  r.loopFor(9400); TEST_ASSERT_EQUAL(1, r.mcu.count("t 16-Cantina.bin\n"));
}
void test_doubt_inside_the_hush_until_500_ms() {
  {  // 1000 ms before the change; the doubt's read agrees: the change goes, on time
    Rig r; r.start("#HLFH60160200"); r.loopFor(100);         // 16 for 9400 ms
    const uint32_t due = r.mcu.first("t 16-Cantina.bin\n").at + 9400;
    r.runTo(due - 1000); r.reading(P15);
    const uint32_t at = r.mcu.now; r.run.tick();             // the one read inside the hush
    TEST_ASSERT_EQUAL_UINT32(at, r.mcu.times("get_playinfo\n").back());
    TEST_ASSERT_TRUE(at > due - 1000 && at <= due - LIST_DOUBT_LAST_MS);
    TEST_ASSERT_EQUAL_UINT32(at + FakeTimedMcu::PLAYINFO_REPLY_MS, r.mcu.now);
    r.loopFor(1500);
    TEST_ASSERT_EQUAL_UINT32(due, r.mcu.times("t 16-Cantina.bin\n").at(1));
    int reads = 0;                                           // nothing else asked between the doubt and the change
    for (uint32_t a : r.mcu.times("get_playinfo\n")) if (a >= due - 1000 && a < due) reads++;
    TEST_ASSERT_EQUAL(2, reads);                             // the reading and the doubt's read
    TEST_ASSERT_FALSE(r.ended());
  }
  {  // the doubt's read disagrees too: taken, no t
    Rig r; r.start("#HLFH60160200"); r.loopFor(100);
    const uint32_t due = r.mcu.first("t 16-Cantina.bin\n").at + 9400;
    r.runTo(due - 1000); r.reading(P15); r.mcu.playinfoNext = {P15};
    r.run.tick();
    TEST_ASSERT_TRUE(r.mcu.times("get_playinfo\n").back() <= due - LIST_DOUBT_LAST_MS);
    TEST_ASSERT_EQUAL_STRING("[list] ended id=41ff76ef why=taken pos=1/1 lap=1", r.reports().back().c_str());
    r.loopFor(2000); TEST_ASSERT_EQUAL(1, r.mcu.count("t 16-Cantina.bin\n"));
  }
  {  // the doubt's read gets no answer within 300 ms: taken, no t, and no settle after the read
    Rig r; r.start("#HLFH60160200"); r.loopFor(100);
    const uint32_t due = r.mcu.first("t 16-Cantina.bin\n").at + 9400;
    r.runTo(due - 1000); r.reading(P15); r.mcu.playinfoSilent = true;
    const uint32_t at = r.mcu.now; r.run.tick();
    TEST_ASSERT_EQUAL_UINT32(at + PLAYINFO_TIMEOUT_MS, r.mcu.now);
    TEST_ASSERT_EQUAL_STRING("[list] ended id=41ff76ef why=taken pos=1/1 lap=1", r.reports().back().c_str());
    r.loopFor(2000); TEST_ASSERT_EQUAL(1, r.mcu.count("t 16-Cantina.bin\n"));
  }
  {  // 400 ms before the change: too late for a read; taken, no t
    Rig r; r.start("#HLFH60160200"); r.loopFor(100);
    const uint32_t due = r.mcu.first("t 16-Cantina.bin\n").at + 9400;
    r.runTo(due - 400); r.reading(P15);
    const size_t sent = r.mcu.sent.size(); r.run.tick();
    TEST_ASSERT_EQUAL(sent, r.mcu.sent.size());              // no read, no t
    TEST_ASSERT_EQUAL_STRING("[list] ended id=41ff76ef why=taken pos=1/1 lap=1", r.reports().back().c_str());
    r.loopFor(2000); TEST_ASSERT_EQUAL(1, r.mcu.count("t 16-Cantina.bin\n"));
  }
}
void test_loop_all_after_the_lists_own_i_is_taken() {
  // after the list's i, the next settings read says "all": ended why=taken
  Rig r; r.start(L3); r.loopFor(100);
  TEST_ASSERT_EQUAL(1, r.mcu.count("i\n"));
  r.mcu.setting = "setting off all 2 3 164 F-S12\n";       // loop all, set behind the fan's back
  r.loopFor(SETTINGS_POLL_MS + 3000);
  TEST_ASSERT_TRUE(r.mcu.count("get_setting\n") >= 1);
  TEST_ASSERT_EQUAL_STRING("[list] ended id=bbcf7e57 why=taken pos=3/3 lap=2", r.reports().back().c_str());
  uint32_t read = r.mcu.times("get_setting\n").back();
  for (auto& x : r.mcu.sent) if (x.line.rfind("t ", 0) == 0) TEST_ASSERT_TRUE(x.at < read);   // no t after it
}
void test_nomcu_ends_the_list() {
  // the MCU goes silent: once the controller says NOMCU, ended why=nomcu, no t after
  Rig r; r.start("#HLFH00210600160020"); r.loopFor(100);    // 21 for 30 s, 16 for 1 s
  r.mcu.silent = true; r.loopFor(60000);                     // five silent polls well before the change
  TEST_ASSERT_EQUAL(FanState::NOMCU, r.fan.status().state);
  TEST_ASSERT_EQUAL_STRING("[list] ended id=8a3ac196 why=nomcu pos=1/2 lap=1", r.reports().back().c_str());
  TEST_ASSERT_EQUAL(0, r.mcu.count("t 16-Cantina.bin\n"));
  TEST_ASSERT_EQUAL(1, r.mcu.count("t 21-Imperial.bin\n"));
}
void test_mirror_drops_only_own_play_lines() {
  int own = 1;
  TEST_ASSERT_TRUE(dropOwnPlayLine("mculog:play file.", own)); TEST_ASSERT_EQUAL(0, own);
  TEST_ASSERT_FALSE(dropOwnPlayLine("mculog:play file.", own));
  own = 1; TEST_ASSERT_FALSE(dropOwnPlayLine("mculog:setting saved", own)); TEST_ASSERT_EQUAL(1, own);
}
void test_end_for_maintenance() {
  Rig r; r.start(L3); r.loopFor(100);
  TEST_ASSERT_TRUE(r.run.endForMaintenance());
  TEST_ASSERT_EQUAL_STRING("[list] ended id=bbcf7e57 why=maintenance pos=1/3 lap=1", r.reports().back().c_str());
  TEST_ASSERT_FALSE(r.run.endForMaintenance());
}

// Task 10: boot, resume and power-on.
void test_reset_resumes_the_current_clip() {
  Rig r; r.seal(1, 2, 2, 2);                               // 16 plays, 10 next
  r.mcu.playinfo = "PlayInfo \"16-Cantina.bin\" playing 2 9\n";
  r.run.boot(false);                                       // READY: boot reads and decides at once
  uint32_t due = listResumeDue(r.fan.playAskedAt(), 9400, 2);
  r.loopFor(10);
  std::string rep = r.reports().at(0);
  TEST_ASSERT_EQUAL_STRING("[list] resumed id=bbcf7e57 pos=2/3 lap=2 slot=16 next=", rep.substr(0, 54).c_str());
  TEST_ASSERT_TRUE(strtoul(rep.c_str() + 54, nullptr, 10) <= 9400 - 3 * LIST_PROGRESS_STEP_MS);
  r.loopFor(9400);
  TEST_ASSERT_EQUAL_UINT32(due, r.mcu.times("t 10-Logo.bin\n").at(0));
  TEST_ASSERT_EQUAL(0, r.mcu.count("i\n"));                // a resume sends no i
}
void test_reset_resumes_the_next_clip() {
  Rig r; r.seal(1, 2, 2, 2); r.mcu.playinfo = "PlayInfo \"10-Logo.bin\" playing 0 2\n";
  r.run.boot(false); r.loopFor(10);
  TEST_ASSERT_NOT_NULL(strstr(r.reports().at(0).c_str(), "resumed id=bbcf7e57 pos=3/3 lap=2 slot=10"));
}
void test_reset_with_another_clip_ends_reset() {
  Rig r; r.seal(1, 2, 2, 2); r.mcu.playinfo = "PlayInfo \"15-Holo.bin\" playing 2 9\n";
  r.run.boot(false); r.loopFor(10);
  TEST_ASSERT_EQUAL_STRING("[list] ended id=bbcf7e57 why=reset pos=2/3 lap=2", r.reports().at(0).c_str());
  TEST_ASSERT_FALSE(listRecordValid(r.rec)); TEST_ASSERT_EQUAL(0, r.mcu.count("t 10-Logo.bin\n"));
}
void test_reset_waits_for_ready_up_to_10_s() {
  Rig r; r.seal(1, 2, 2, 2); r.mcu.silent = true; r.fan.begin(r.mcu.now);
  r.run.boot(false); r.loopFor(9000);
  TEST_ASSERT_TRUE(r.reports().empty());
  r.loopFor(1500);
  TEST_ASSERT_EQUAL_STRING("[list] ended id=bbcf7e57 why=reset pos=2/3 lap=2", r.reports().at(0).c_str());
}
void test_power_on_reports_same_new_or_dash() {
  Rig a; a.seal(1, 2, 2, 2); a.mcu.playinfo = "PlayInfo \"16-Cantina.bin\" playing 2 9\n";
  a.run.boot(true); a.loopFor(10);
  TEST_ASSERT_EQUAL_STRING("[list] ended id=bbcf7e57 why=power pos=2/3 lap=2 mcu=same", a.reports().at(0).c_str());
  Rig b; b.seal(1, 2, 2, 2); b.mcu.setting = "setting off all 2 3 164 F-S12\n"; b.fan.begin(b.mcu.now);
  b.run.boot(true); b.loopFor(10);
  TEST_ASSERT_NOT_NULL(strstr(b.reports().at(0).c_str(), "why=power pos=2/3 lap=2 mcu=new"));
  Rig c; c.seal(1, 2, 2, 2); c.mcu.silent = true; c.fan.begin(c.mcu.now);
  c.run.boot(true); c.loopFor(10);
  TEST_ASSERT_NOT_NULL(strstr(c.reports().at(0).c_str(), "why=power pos=2/3 lap=2 mcu=-"));
  for (Rig* x : {&a, &b, &c}) TEST_ASSERT_EQUAL(0, x->mcu.count("t 10-Logo.bin\n"));
}
void test_no_record_boots_quietly() {
  Rig r; r.run.boot(true); r.loopFor(10);
  TEST_ASSERT_TRUE(r.reports().empty()); TEST_ASSERT_EQUAL(ListState::IDLE, r.box.state());
}
void test_a_command_before_the_decision_wins() {
  Rig r; r.seal(1, 2, 2, 2); r.mcu.silent = true; r.fan.begin(r.mcu.now);
  r.run.boot(false); r.box.cancel(ListWhy::HLFT); r.mcu.silent = false; r.loopFor(11000);
  auto rep = r.reports();
  TEST_ASSERT_EQUAL(1, (int)rep.size());
  TEST_ASSERT_EQUAL_STRING("[list] ended id=bbcf7e57 why=#HLFT pos=2/3 lap=2", rep[0].c_str());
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
  RUN_TEST(test_unconfirmed_change_reported_before_its_closing_settle);
  RUN_TEST(test_rooms_fit_exactly_at_their_edge);
  RUN_TEST(test_restore_after_a_lease_waits_for_the_long_room);
  RUN_TEST(test_each_poll_read_checks_its_own_room);
  RUN_TEST(test_no_list_everything_may_start);
  RUN_TEST(test_never_bluetooth_during_a_list_and_waits_step_50);
  RUN_TEST(test_beat_runs_after_each_change_with_short_clips);
  RUN_TEST(test_work_kinds);
  RUN_TEST(test_person_command_mid_change_sends_nothing_more);
  RUN_TEST(test_person_command_during_entry_1_sends_no_loop_one);
  RUN_TEST(test_end_outside_the_hush_stops_the_list);
  RUN_TEST(test_two_readings_of_another_clip_end_taken);
  RUN_TEST(test_a_reading_within_1_s_of_a_change_does_not_count);
  RUN_TEST(test_doubt_read_at_once_clears_on_agreement);
  RUN_TEST(test_silent_doubt_read_far_from_the_change_settles_then_taken);
  RUN_TEST(test_doubt_inside_the_hush_until_500_ms);
  RUN_TEST(test_loop_all_after_the_lists_own_i_is_taken);
  RUN_TEST(test_nomcu_ends_the_list);
  RUN_TEST(test_mirror_drops_only_own_play_lines);
  RUN_TEST(test_end_for_maintenance);
  RUN_TEST(test_reset_resumes_the_current_clip);
  RUN_TEST(test_reset_resumes_the_next_clip);
  RUN_TEST(test_reset_with_another_clip_ends_reset);
  RUN_TEST(test_reset_waits_for_ready_up_to_10_s);
  RUN_TEST(test_power_on_reports_same_new_or_dash);
  RUN_TEST(test_no_record_boots_quietly);
  RUN_TEST(test_a_command_before_the_decision_wins);
  return UNITY_END();
}
