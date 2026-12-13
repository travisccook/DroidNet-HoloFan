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
  return UNITY_END();
}
