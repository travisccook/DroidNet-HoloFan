#include <unity.h>
#include <string.h>
#include <string>
#include <type_traits>
#include <vector>
#include "ListMailbox.h"
#include "ListReport.h"

using namespace fanlogic;
using holofan::ListRefuse;
using holofan::ListRequest;
using holofan::ListWhy;

// A fake lock: depth now, the deepest it went, and how many times it was taken.
static int g_depth = 0, g_maxDepth = 0, g_takes = 0;
static void fakeTake() {
  g_depth++;
  g_takes++;
  if (g_depth > g_maxDepth) g_maxDepth = g_depth;
}
static void fakeGive() { g_depth--; }
static const ListLock kLock{fakeTake, fakeGive};

static ListRecord g_rec;
static ListMailbox g_box;

// 21/100, 16/200, 10/60 with early 60: id bbcf7e57.
static const char* const L3 = "#HLFH60210100160200100060";
static const char POOL3[] = "21-Imperial.bin\0" "16-Cantina.bin\0" "10-Rebel.bin\0";   // every slot named
static const char POOL2[] = "21-Imperial.bin\0" "16-Cantina.bin\0";                    // slot 10 skipped

static_assert(std::is_trivially_default_constructible<ListMailbox>::value, "a static mailbox lands in .bss");
static_assert(sizeof(ListReport) == 20, "one ring record");

void setUp() {
  g_depth = g_maxDepth = g_takes = 0;
  memset(&g_rec, 0, sizeof(g_rec));
  g_box = ListMailbox();
  g_box.attach(&g_rec, kLock);
}

void tearDown() {
  TEST_ASSERT_EQUAL(0, g_depth);
  TEST_ASSERT_LESS_OR_EQUAL(1, g_maxDepth);
}

static ListRequest req(const char* line) {
  ListRequest r{};
  TEST_ASSERT_TRUE(holofan::parseListStart(line, r));
  return r;
}

static std::string fmt(const ListReport& r, const uint8_t* slots = nullptr, int n = 0) {
  char o[161];
  TEST_ASSERT_TRUE(formatListReport(r, slots, n, o, sizeof(o)) > 0);
  return o;
}

// Pops every ring record through peekReport and formatListReport.
static std::vector<std::string> lines(ListMailbox& box, std::vector<uint8_t>* to = nullptr) {
  std::vector<std::string> out;
  ListReport r;
  uint8_t slots[holofan::LIST_FAN_MAX];
  int n = 0;
  while (box.peekReport(r, slots, n)) {
    out.push_back(fmt(r, slots, n));
    if (to) to->push_back(r.to);
    box.popReport();
  }
  return out;
}

static void expectLines(const std::vector<std::string>& want, const std::vector<std::string>& got) {
  TEST_ASSERT_EQUAL(want.size(), got.size());
  for (size_t i = 0; i < want.size() && i < got.size(); i++) TEST_ASSERT_EQUAL_STRING(want[i].c_str(), got[i].c_str());
}

static void pool(ListMailbox& box, const char* names, size_t size) { memcpy(box.record().names, names, size); }

// L3 from node 7 at 1000, taken, every slot named, entry 1 (slot 21) playing
// in lap 1, entry 2 next, due at 5400. Returns the generation.
static uint32_t startPlaying(ListMailbox& box) {
  uint32_t gen = box.put(req(L3), 7, 1000).gen;
  uint32_t at = 0;
  TEST_ASSERT_TRUE(box.take(gen, at));
  pool(box, POOL3, sizeof(POOL3));
  TEST_ASSERT_TRUE(box.commit(gen, ListProgress{0, 1, 1, 1, 5400, ListState::PLAYING}, nullptr));
  return gen;
}

void test_format_every_kind() {
  uint8_t sk[] = {10};
  char o[161];
  ListReport s{ListKind::STARTED, 7, 60, 0, 0xbbcf7e57, 0, 2};
  formatListReport(s, sk, 1, o, sizeof(o));
  TEST_ASSERT_EQUAL_STRING("[list] started id=bbcf7e57 n=2 e=60 skip=10", o);
  formatListReport(s, nullptr, 0, o, sizeof(o));
  TEST_ASSERT_EQUAL_STRING("[list] started id=bbcf7e57 n=2 e=60 skip=-", o);
  ListReport c{ListKind::CLIP, 7, 1, 0, 0x384e743d, 3, 8, 10, 0, 2, 4, 142};
  formatListReport(c, nullptr, 0, o, sizeof(o));
  TEST_ASSERT_EQUAL_STRING("[list] clip id=384e743d pos=3/8 lap=2 slot=10 try=1 conf=reply ms=142 late=4", o);
  ListReport e{ListKind::ENDED, 7, (uint8_t)ListWhy::POWER, (uint8_t)ListMcu::SAME, 0x384e743d, 3, 8, 0, 0, 2};
  formatListReport(e, nullptr, 0, o, sizeof(o));
  TEST_ASSERT_EQUAL_STRING("[list] ended id=384e743d why=power pos=3/8 lap=2 mcu=same", o);
  ListReport n{ListKind::NONE, 7, (uint8_t)ListWhy::NONE, 0, 0};
  formatListReport(n, nullptr, 0, o, sizeof(o));
  TEST_ASSERT_EQUAL_STRING("[list] none id=- last=-", o);

  ListReport w{ListKind::WAITING, 9, 0, 0, 0xbbcf7e57};
  TEST_ASSERT_EQUAL_STRING("[list] waiting id=bbcf7e57", fmt(w).c_str());
  ListReport al{ListKind::ALREADY, 9, 0, 0, 0xbbcf7e57, 1, 3, 0, 0, 1};
  TEST_ASSERT_EQUAL_STRING("[list] already id=bbcf7e57 pos=1/3 lap=1", fmt(al).c_str());
  ListReport rf{ListKind::REFUSED, 7, (uint8_t)ListRefuse::NOSLOT, 0, 0xbbcf7e57};
  TEST_ASSERT_EQUAL_STRING("[list] refused id=bbcf7e57 why=noslot", fmt(rf).c_str());
  rf.a = (uint8_t)ListRefuse::BUSY;
  TEST_ASSERT_EQUAL_STRING("[list] refused id=bbcf7e57 why=busy", fmt(rf).c_str());
  ListReport m{ListKind::MISSED, 7, 0, 0, 0x384e743d, 4, 8, 15, 0, 2, 31, 1520};
  TEST_ASSERT_EQUAL_STRING("[list] missed id=384e743d pos=4/8 lap=2 slot=15 ms=1520 late=31", fmt(m).c_str());
  ListReport ef{ListKind::ENDED, 7, (uint8_t)ListWhy::HLFF, (uint8_t)ListMcu::NONE, 0x384e743d, 0, 8, 0, 0, 0};
  TEST_ASSERT_EQUAL_STRING("[list] ended id=384e743d why=#HLFF pos=0/8 lap=0", fmt(ef).c_str());
  ListReport ed{ListKind::ENDED, 7, (uint8_t)ListWhy::POWER, (uint8_t)ListMcu::DASH, 0x384e743d, 3, 8, 0, 0, 2};
  TEST_ASSERT_EQUAL_STRING("[list] ended id=384e743d why=power pos=3/8 lap=2 mcu=-", fmt(ed).c_str());
  ed.b = (uint8_t)ListMcu::NEW;
  TEST_ASSERT_EQUAL_STRING("[list] ended id=384e743d why=power pos=3/8 lap=2 mcu=new", fmt(ed).c_str());
  ListReport rs{ListKind::RESUMED, 7, 0, 0, 0x384e743d, 3, 8, 10, 0, 2, 0, 2380};
  TEST_ASSERT_EQUAL_STRING("[list] resumed id=384e743d pos=3/8 lap=2 slot=10 next=2380", fmt(rs).c_str());
  uint8_t two[] = {21, 16};
  ListReport p{ListKind::PLAYING, 9, 60, 0, 0xbbcf7e57, 1, 2, 21, 0, 1, 0, 4000};
  TEST_ASSERT_EQUAL_STRING("[list] playing id=bbcf7e57 pos=1/2 lap=1 slot=21 next=4000 e=60 slots=2116",
                           fmt(p, two, 2).c_str());
  ListReport st{ListKind::STARTING, 9, 0, 0, 0xbbcf7e57};
  TEST_ASSERT_EQUAL_STRING("[list] starting id=bbcf7e57", fmt(st).c_str());
  ListReport nr{ListKind::NONE, 9, (uint8_t)ListWhy::REFUSED, 1, 0xbbcf7e57};
  TEST_ASSERT_EQUAL_STRING("[list] none id=bbcf7e57 last=refused", fmt(nr).c_str());
}

void test_format_two_digit_slots_early_and_hex() {
  uint8_t zero[] = {0, 5};
  ListReport s{ListKind::STARTED, 7, 5, 0, 0x0000a01f, 0, 1};
  TEST_ASSERT_EQUAL_STRING("[list] started id=0000a01f n=1 e=05 skip=0005", fmt(s, zero, 2).c_str());
  ListReport c{ListKind::CLIP, 7, 2, 1, 0x3451e606, 1, 1, 0, 0, 1, 0, 3};
  TEST_ASSERT_EQUAL_STRING("[list] clip id=3451e606 pos=1/1 lap=1 slot=00 try=2 conf=playinfo ms=3 late=0",
                           fmt(c).c_str());
}

void test_clamp_ms_and_next() {
  TEST_ASSERT_EQUAL_UINT16(142, listClampMs(142));
  TEST_ASSERT_EQUAL_UINT16(9999, listClampMs(9999));
  TEST_ASSERT_EQUAL_UINT16(9999, listClampMs(10000));
  TEST_ASSERT_EQUAL_UINT16(9999, listClampMs(0xFFFFFFFFu));
  // The formatter never writes past the contract's limits, whatever it is given.
  ListReport m{ListKind::MISSED, 7, 0, 0, 0x384e743d, 4, 8, 15, 0, 2, 12000, 70000};
  TEST_ASSERT_EQUAL_STRING("[list] missed id=384e743d pos=4/8 lap=2 slot=15 ms=9999 late=9999", fmt(m).c_str());
  ListReport rs{ListKind::RESUMED, 7, 0, 0, 0x384e743d, 3, 8, 10, 0, 2, 0, 600000};
  TEST_ASSERT_EQUAL_STRING("[list] resumed id=384e743d pos=3/8 lap=2 slot=10 next=499950", fmt(rs).c_str());
}

void test_longest_lines_fit() {
  uint8_t all[30];
  for (int i = 0; i < 30; i++) all[i] = (uint8_t)i;
  char o[161];
  ListReport p{ListKind::PLAYING, 7, 60, 0, 0x384e743d, 30, 30, 29, 0, 65535, 0, 499950};
  TEST_ASSERT_EQUAL(138, formatListReport(p, all, 30, o, sizeof(o)));
  ListReport c{ListKind::CLIP, 7, 2, 1, 0x384e743d, 30, 30, 29, 0, 65535, 9999, 9999};
  TEST_ASSERT_EQUAL(89, formatListReport(c, nullptr, 0, o, sizeof(o)));
  ListReport e{ListKind::ENDED, 7, (uint8_t)ListWhy::POWER, (uint8_t)ListMcu::SAME, 1, 30, 30, 0, 0, 65535};
  TEST_ASSERT_EQUAL(63, formatListReport(e, nullptr, 0, o, sizeof(o)));
  ListReport s{ListKind::STARTED, 7, 60, 0, 1, 0, 1};
  TEST_ASSERT_EQUAL(99, formatListReport(s, all + 1, 29, o, sizeof(o)));
  ListReport n{ListKind::NONE, 7, (uint8_t)ListWhy::MAINTENANCE, 1, 0x384e743d};
  TEST_ASSERT_EQUAL(40, formatListReport(n, nullptr, 0, o, sizeof(o)));
  TEST_ASSERT_EQUAL(-1, formatListReport(p, all, 30, o, 100));
  TEST_ASSERT_EQUAL_STRING("", o);                                  // nothing half-written
  TEST_ASSERT_EQUAL(138, formatListReport(p, all, 30, o, 139));     // exactly room for it and its NUL
  TEST_ASSERT_EQUAL(-1, formatListReport(p, all, 30, o, 138));
}

void test_put_new_waiting_already() {
  ListPutResult r = g_box.put(req(L3), 7, 1000);
  TEST_ASSERT_EQUAL(ListPut::NEW, r.kind);
  TEST_ASSERT_EQUAL_UINT32(1, r.gen);
  TEST_ASSERT_EQUAL(7, r.reply.to);
  TEST_ASSERT_EQUAL_STRING("[list] waiting id=bbcf7e57", fmt(r.reply).c_str());
  TEST_ASSERT_EQUAL(ListState::STARTING, g_box.state());
  TEST_ASSERT_TRUE(g_box.current(1));

  r = g_box.put(req(L3), 9, 1100);
  TEST_ASSERT_EQUAL(ListPut::WAITING, r.kind);
  TEST_ASSERT_EQUAL(9, r.reply.to);
  TEST_ASSERT_EQUAL_STRING("[list] waiting id=bbcf7e57", fmt(r.reply).c_str());
  TEST_ASSERT_EQUAL_UINT32(1, r.gen);
  TEST_ASSERT_EQUAL_UINT32(1, g_box.gen());

  uint32_t at = 0;
  TEST_ASSERT_TRUE(g_box.take(1, at));
  TEST_ASSERT_EQUAL_UINT32(1000, at);                              // the first put's time, not the repeat's
  TEST_ASSERT_EQUAL(7, g_box.record().starter);                    // the starter stays the first sender
  pool(g_box, POOL3, sizeof(POOL3));
  TEST_ASSERT_TRUE(g_box.commit(1, ListProgress{0, 1, 1, 1, 5400, ListState::PLAYING}, nullptr));
  r = g_box.put(req(L3), 9, 1200);
  TEST_ASSERT_EQUAL(ListPut::ALREADY, r.kind);
  TEST_ASSERT_EQUAL(9, r.reply.to);
  TEST_ASSERT_EQUAL_STRING("[list] already id=bbcf7e57 pos=1/3 lap=1", fmt(r.reply).c_str());
  TEST_ASSERT_EQUAL_UINT32(1, g_box.gen());
  TEST_ASSERT_EQUAL(ListState::PLAYING, g_box.state());
  TEST_ASSERT_TRUE(lines(g_box).empty());                          // the replies are not ring records
}

void test_another_list_ends_the_old_one_to_its_starter() {
  startPlaying(g_box);
  ListPutResult r = g_box.put(req("#HLFH60160200"), 9, 2000);
  TEST_ASSERT_EQUAL(ListPut::NEW, r.kind);
  TEST_ASSERT_EQUAL_UINT32(2, r.gen);
  TEST_ASSERT_EQUAL(9, r.reply.to);
  TEST_ASSERT_EQUAL_STRING("[list] waiting id=41ff76ef", fmt(r.reply).c_str());
  std::vector<uint8_t> to;
  expectLines({"[list] ended id=bbcf7e57 why=#HLFH pos=1/3 lap=1"}, lines(g_box, &to));
  TEST_ASSERT_EQUAL(7, to[0]);
  TEST_ASSERT_FALSE(g_box.current(1));
  TEST_ASSERT_TRUE(g_box.current(2));
  TEST_ASSERT_EQUAL(ListState::STARTING, g_box.state());
  TEST_ASSERT_FALSE(listRecordValid(g_rec));                       // the old list's record is cleared
  uint32_t at = 0;
  TEST_ASSERT_FALSE(g_box.take(1, at));
  TEST_ASSERT_TRUE(g_box.take(2, at));
  TEST_ASSERT_EQUAL_UINT32(2000, at);
  TEST_ASSERT_EQUAL(9, g_box.record().starter);
}

void test_take_writes_the_request_into_the_record() {
  memset(&g_rec, 0x5A, sizeof(g_rec));                             // an old list's bytes
  g_box = ListMailbox();
  g_box.attach(&g_rec, kLock);
  uint32_t gen = g_box.put(req(L3), 7, 1000).gen;
  uint32_t at = 0;
  TEST_ASSERT_TRUE(g_box.take(gen, at));
  TEST_ASSERT_FALSE(g_box.take(gen, at));                          // once
  const ListRecord& r = g_box.record();
  TEST_ASSERT_TRUE(listRecordValid(r));
  TEST_ASSERT_EQUAL_HEX32(0xbbcf7e57, r.id);
  TEST_ASSERT_EQUAL(7, r.starter);
  TEST_ASSERT_EQUAL(60, r.early);
  TEST_ASSERT_EQUAL(3, r.count);
  TEST_ASSERT_EQUAL(21, r.slot[0]); TEST_ASSERT_EQUAL(16, r.slot[1]); TEST_ASSERT_EQUAL(10, r.slot[2]);
  TEST_ASSERT_EQUAL(100, r.frames[0]); TEST_ASSERT_EQUAL(200, r.frames[1]); TEST_ASSERT_EQUAL(60, r.frames[2]);
  TEST_ASSERT_EQUAL(LIST_NO_ENTRY, r.cur);
  TEST_ASSERT_EQUAL(0, r.lap);
  TEST_ASSERT_EQUAL(0, r.names[0]);                                // the pool starts empty
  TEST_ASSERT_EQUAL(0, r.slot[3]);                                 // nothing left from the old bytes
  TEST_ASSERT_EQUAL(ListState::STARTING, g_box.state());
}

void test_cancel_untaken_and_taken() {
  TEST_ASSERT_FALSE(g_box.cancel(ListWhy::HLFF));
  TEST_ASSERT_TRUE(lines(g_box).empty());

  g_box.put(req(L3), 7, 1000);
  TEST_ASSERT_TRUE(g_box.cancel(ListWhy::HLFF));
  std::vector<uint8_t> to;
  expectLines({"[list] ended id=bbcf7e57 why=#HLFF pos=0/3 lap=0"}, lines(g_box, &to));
  TEST_ASSERT_EQUAL(7, to[0]);
  TEST_ASSERT_EQUAL(ListState::IDLE, g_box.state());
  uint8_t sl[holofan::LIST_FAN_MAX];
  int n = -1;
  TEST_ASSERT_EQUAL_STRING("[list] none id=bbcf7e57 last=#HLFF", fmt(g_box.answer(1500, 9, sl, n)).c_str());
  TEST_ASSERT_EQUAL(0, n);

  uint32_t gen = g_box.put(req(L3), 7, 2000).gen;
  TEST_ASSERT_FALSE(g_box.cancel(ListWhy::UPLOAD, false));        // a lease never ends a list not yet taken
  TEST_ASSERT_EQUAL(ListState::STARTING, g_box.state());
  TEST_ASSERT_TRUE(g_box.current(gen));
  TEST_ASSERT_TRUE(lines(g_box).empty());
  uint32_t at = 0;
  TEST_ASSERT_TRUE(g_box.take(gen, at));
  TEST_ASSERT_TRUE(listRecordValid(g_rec));
  TEST_ASSERT_TRUE(g_box.cancel(ListWhy::UPLOAD, false));
  expectLines({"[list] ended id=bbcf7e57 why=upload pos=0/3 lap=0"}, lines(g_box));
  TEST_ASSERT_FALSE(listRecordValid(g_rec));
  TEST_ASSERT_FALSE(g_box.current(gen));
  TEST_ASSERT_EQUAL_UINT32(gen + 1, g_box.gen());
  TEST_ASSERT_EQUAL_STRING("[list] none id=bbcf7e57 last=upload", fmt(g_box.answer(2500, 9, sl, n)).c_str());
}

void test_refuse_untaken_and_none_answer() {
  uint8_t sl[holofan::LIST_FAN_MAX];
  int n = -1;
  ListReport a = g_box.answer(100, 9, sl, n);
  TEST_ASSERT_EQUAL(9, a.to);
  TEST_ASSERT_EQUAL_STRING("[list] none id=- last=-", fmt(a).c_str());
  TEST_ASSERT_EQUAL(0, n);

  g_box.put(req(L3), 7, 1000);
  TEST_ASSERT_TRUE(g_box.refuse(1, ListRefuse::NOSLOT));
  std::vector<uint8_t> to;
  expectLines({"[list] refused id=bbcf7e57 why=noslot"}, lines(g_box, &to));
  TEST_ASSERT_EQUAL(7, to[0]);
  TEST_ASSERT_EQUAL(ListState::IDLE, g_box.state());
  a = g_box.answer(1500, 9, sl, n);
  TEST_ASSERT_EQUAL(9, a.to);
  TEST_ASSERT_EQUAL_STRING("[list] none id=bbcf7e57 last=refused", fmt(a).c_str());
  TEST_ASSERT_FALSE(g_box.refuse(1, ListRefuse::BUSY));           // stale
  TEST_ASSERT_TRUE(lines(g_box).empty());
}

void test_refuse_after_take_clears_the_record() {
  uint32_t gen = g_box.put(req(L3), 7, 1000).gen;
  uint32_t at = 0;
  TEST_ASSERT_TRUE(g_box.take(gen, at));
  TEST_ASSERT_TRUE(g_box.refuse(gen, ListRefuse::NAMES));
  expectLines({"[list] refused id=bbcf7e57 why=names"}, lines(g_box));
  TEST_ASSERT_FALSE(listRecordValid(g_rec));
  TEST_ASSERT_FALSE(g_box.current(gen));
  TEST_ASSERT_FALSE(g_box.cancel(ListWhy::HLFF));                  // nothing left to end
}

void test_answer_starting_and_playing() {
  g_box.put(req(L3), 7, 1000);
  uint8_t sl[holofan::LIST_FAN_MAX];
  int n = -1;
  ListReport a = g_box.answer(1100, 9, sl, n);
  TEST_ASSERT_EQUAL(9, a.to);
  TEST_ASSERT_EQUAL_STRING("[list] starting id=bbcf7e57", fmt(a).c_str());
  TEST_ASSERT_EQUAL(0, n);
  uint8_t pos = 9, count = 9;
  g_box.statusField(pos, count);
  TEST_ASSERT_EQUAL(0, pos);
  TEST_ASSERT_EQUAL(0, count);

  uint32_t at = 0;
  TEST_ASSERT_TRUE(g_box.take(1, at));
  pool(g_box, POOL2, sizeof(POOL2));
  TEST_ASSERT_TRUE(g_box.commit(1, ListProgress{0, 1, 1, 1, 1000 + 4400, ListState::PLAYING}, nullptr));
  a = g_box.answer(1000 + 400, 9, sl, n);
  TEST_ASSERT_EQUAL(9, a.to);
  TEST_ASSERT_EQUAL(2, n);
  TEST_ASSERT_EQUAL_STRING("[list] playing id=bbcf7e57 pos=1/2 lap=1 slot=21 next=4000 e=60 slots=2116",
                           fmt(a, sl, n).c_str());
  a = g_box.answer(1000 + 4400 + 50, 9, sl, n);                    // due already: being sent
  TEST_ASSERT_EQUAL_STRING("[list] playing id=bbcf7e57 pos=1/2 lap=1 slot=21 next=0 e=60 slots=2116",
                           fmt(a, sl, n).c_str());
  g_box.statusField(pos, count);
  TEST_ASSERT_EQUAL(1, pos);
  TEST_ASSERT_EQUAL(2, count);
}

void test_full_ring_drops_the_oldest() {                          // Review Focus 5
  uint32_t gen = startPlaying(g_box);
  for (uint8_t p = 1; p <= 5; p++) {
    ListReport c{ListKind::CLIP, 0, 1, 0, 0, p, 5, 21, 0, 1, 0, 100};   // to and id come from the list
    TEST_ASSERT_TRUE(g_box.commit(gen, ListProgress{0, 1, 1, 1, 5400, ListState::PLAYING}, &c));
  }
  std::vector<uint8_t> to;
  expectLines({"[list] clip id=bbcf7e57 pos=2/5 lap=1 slot=21 try=1 conf=reply ms=100 late=0",
               "[list] clip id=bbcf7e57 pos=3/5 lap=1 slot=21 try=1 conf=reply ms=100 late=0",
               "[list] clip id=bbcf7e57 pos=4/5 lap=1 slot=21 try=1 conf=reply ms=100 late=0",
               "[list] clip id=bbcf7e57 pos=5/5 lap=1 slot=21 try=1 conf=reply ms=100 late=0"},
              lines(g_box, &to));
  for (uint8_t t : to) TEST_ASSERT_EQUAL(7, t);
  TEST_ASSERT_EQUAL_UINT32(1, g_box.dropped());

  for (uint8_t p = 1; p <= 4; p++) {
    ListReport c{ListKind::CLIP, 0, 1, 0, 0, p, 5, 21, 0, 1, 0, 100};
    TEST_ASSERT_TRUE(g_box.commit(gen, ListProgress{0, 1, 1, 1, 5400, ListState::PLAYING}, &c));
  }
  TEST_ASSERT_TRUE(g_box.cancel(ListWhy::HLFT));
  expectLines({"[list] clip id=bbcf7e57 pos=2/5 lap=1 slot=21 try=1 conf=reply ms=100 late=0",
               "[list] clip id=bbcf7e57 pos=3/5 lap=1 slot=21 try=1 conf=reply ms=100 late=0",
               "[list] clip id=bbcf7e57 pos=4/5 lap=1 slot=21 try=1 conf=reply ms=100 late=0",
               "[list] ended id=bbcf7e57 why=#HLFT pos=1/3 lap=1"},
              lines(g_box));
  TEST_ASSERT_EQUAL_UINT32(2, g_box.dropped());
}

// The mesh peeks a record, sends it with the lock free, then pops it. If the
// MCU task fills the ring meanwhile, the peeked record is the one dropped, and
// the pop must not take the next record, which was never sent.
void test_pop_after_the_peeked_record_was_dropped_pops_nothing() {
  uint32_t gen = startPlaying(g_box);
  ListReport c{ListKind::CLIP, 0, 1, 0, 0, 1, 5, 21, 0, 1, 0, 100};
  TEST_ASSERT_TRUE(g_box.commit(gen, ListProgress{0, 1, 1, 1, 5400, ListState::PLAYING}, &c));
  ListReport r;
  uint8_t sl[holofan::LIST_FAN_MAX];
  int n = 0;
  TEST_ASSERT_TRUE(g_box.peekReport(r, sl, n));
  TEST_ASSERT_EQUAL(1, r.pos);                                     // being sent
  for (uint8_t p = 2; p <= 5; p++) {
    c.pos = p;
    TEST_ASSERT_TRUE(g_box.commit(gen, ListProgress{0, 1, 1, 1, 5400, ListState::PLAYING}, &c));
  }
  g_box.popReport();                                               // the send is over
  expectLines({"[list] clip id=bbcf7e57 pos=2/5 lap=1 slot=21 try=1 conf=reply ms=100 late=0",
               "[list] clip id=bbcf7e57 pos=3/5 lap=1 slot=21 try=1 conf=reply ms=100 late=0",
               "[list] clip id=bbcf7e57 pos=4/5 lap=1 slot=21 try=1 conf=reply ms=100 late=0",
               "[list] clip id=bbcf7e57 pos=5/5 lap=1 slot=21 try=1 conf=reply ms=100 late=0"},
              lines(g_box));
  TEST_ASSERT_EQUAL_UINT32(1, g_box.dropped());
}

void test_started_reads_its_skips_from_the_record() {
  uint32_t gen = g_box.put(req(L3), 7, 1000).gen;
  uint32_t at = 0;
  TEST_ASSERT_TRUE(g_box.take(gen, at));
  pool(g_box, POOL2, sizeof(POOL2));
  ListReport s{ListKind::STARTED, 0, 60, 0, 0, 0, 2};
  TEST_ASSERT_TRUE(g_box.commit(gen, ListProgress{LIST_NO_ENTRY, 0, 0, 1, 1000, ListState::STARTING}, &s));
  TEST_ASSERT_TRUE(listRecordValid(g_rec));                        // resealed with the pool
  TEST_ASSERT_TRUE(g_box.cancel(ListWhy::HLFF));                   // an end before the mesh sent it
  std::vector<uint8_t> to;
  expectLines({"[list] started id=bbcf7e57 n=2 e=60 skip=10", "[list] ended id=bbcf7e57 why=#HLFF pos=0/3 lap=0"},
              lines(g_box, &to));
  TEST_ASSERT_EQUAL(7, to[0]);
  TEST_ASSERT_EQUAL(7, to[1]);
  TEST_ASSERT_EQUAL_UINT32(0, g_box.dropped());
}

void test_started_of_a_replaced_list_is_dropped() {
  uint32_t gen = g_box.put(req(L3), 7, 1000).gen;
  uint32_t at = 0;
  TEST_ASSERT_TRUE(g_box.take(gen, at));
  pool(g_box, POOL2, sizeof(POOL2));
  ListReport s{ListKind::STARTED, 0, 60, 0, 0, 0, 2};
  TEST_ASSERT_TRUE(g_box.commit(gen, ListProgress{LIST_NO_ENTRY, 0, 0, 1, 1000, ListState::STARTING}, &s));
  uint32_t gen2 = g_box.put(req("#HLFH60160200"), 9, 2000).gen;
  TEST_ASSERT_TRUE(g_box.take(gen2, at));                          // the new list owns the pool now
  std::vector<uint8_t> to;
  expectLines({"[list] ended id=bbcf7e57 why=#HLFH pos=0/3 lap=0"}, lines(g_box, &to));
  TEST_ASSERT_EQUAL(7, to[0]);
  TEST_ASSERT_EQUAL_UINT32(1, g_box.dropped());
}

void test_stale_commit_changes_nothing() {
  uint32_t gen = g_box.put(req(L3), 7, 1000).gen;
  uint32_t at = 0;
  TEST_ASSERT_TRUE(g_box.take(gen, at));
  pool(g_box, POOL3, sizeof(POOL3));
  TEST_ASSERT_TRUE(g_box.cancel(ListWhy::HLFT));
  expectLines({"[list] ended id=bbcf7e57 why=#HLFT pos=0/3 lap=0"}, lines(g_box));
  ListReport c{ListKind::CLIP, 0, 1, 0, 0, 1, 3, 21, 0, 1, 0, 100};
  TEST_ASSERT_FALSE(g_box.commit(gen, ListProgress{0, 1, 1, 1, 5400, ListState::PLAYING}, &c));
  TEST_ASSERT_TRUE(lines(g_box).empty());
  TEST_ASSERT_FALSE(listRecordValid(g_rec));
  TEST_ASSERT_EQUAL(ListState::IDLE, g_box.state());
  TEST_ASSERT_FALSE(g_box.finish(gen, ListWhy::FAILED));
  TEST_ASSERT_TRUE(lines(g_box).empty());
}

void test_commit_refuses_a_progress_outside_the_record() {
  uint32_t gen = g_box.put(req(L3), 7, 1000).gen;
  uint32_t at = 0;
  TEST_ASSERT_TRUE(g_box.take(gen, at));
  pool(g_box, POOL3, sizeof(POOL3));
  ListReport c{ListKind::CLIP, 0, 1, 0, 0, 1, 3, 21, 0, 1, 0, 100};
  TEST_ASSERT_FALSE(g_box.commit(gen, ListProgress{0, 3, 1, 1, 0, ListState::PLAYING}, &c));            // next
  TEST_ASSERT_FALSE(g_box.commit(gen, ListProgress{3, 1, 1, 1, 0, ListState::PLAYING}, &c));            // cur
  TEST_ASSERT_FALSE(g_box.commit(gen, ListProgress{LIST_NO_ENTRY, 1, 0, 1, 0, ListState::PLAYING}, &c));
  TEST_ASSERT_FALSE(g_box.commit(gen, ListProgress{0, 1, 1, 1, 0, ListState::IDLE}, &c));
  TEST_ASSERT_TRUE(lines(g_box).empty());
  TEST_ASSERT_EQUAL(ListState::STARTING, g_box.state());
  TEST_ASSERT_TRUE(g_box.current(gen));
}

void test_finish_ends_with_the_runners_reason() {
  uint32_t gen = startPlaying(g_box);
  ListReport m{ListKind::MISSED, 0, 0, 0, 0, 2, 3, 16, 0, 1, 0, 1520};
  TEST_ASSERT_TRUE(g_box.commit(gen, ListProgress{0, 2, 1, 1, 6400, ListState::PLAYING}, &m));
  TEST_ASSERT_TRUE(g_box.finish(gen, ListWhy::FAILED, ListMcu::SAME));   // mcu= only with why=power
  std::vector<uint8_t> to;
  expectLines({"[list] missed id=bbcf7e57 pos=2/3 lap=1 slot=16 ms=1520 late=0",
               "[list] ended id=bbcf7e57 why=failed pos=1/3 lap=1"},
              lines(g_box, &to));
  TEST_ASSERT_EQUAL(7, to[1]);
  TEST_ASSERT_FALSE(listRecordValid(g_rec));
  TEST_ASSERT_FALSE(g_box.current(gen));
  TEST_ASSERT_FALSE(g_box.finish(gen, ListWhy::FAILED));
  uint8_t sl[holofan::LIST_FAN_MAX];
  int n = 0;
  TEST_ASSERT_EQUAL_STRING("[list] none id=bbcf7e57 last=failed", fmt(g_box.answer(9000, 9, sl, n)).c_str());
}

void test_attach_with_valid_and_invalid_record() {
  // A sealed record from before an ESP reset: L3 from node 7, entry 1 playing in lap 1.
  ListRecord r;
  memset(&r, 0, sizeof(r));
  ListRequest q = req(L3);
  r.id = q.id;
  r.starter = 7;
  r.early = q.early;
  r.count = q.count;
  memcpy(r.slot, q.slot, sizeof(r.slot));
  memcpy(r.frames, q.frames, sizeof(r.frames));
  memcpy(r.names, POOL3, sizeof(POOL3));
  r.cur = 0;
  r.lap = 1;
  r.next = 1;
  r.nextLap = 1;
  listRecordSeal(r);

  ListMailbox box = ListMailbox();
  box.attach(&r, kLock);
  TEST_ASSERT_EQUAL(ListState::STARTING, box.state());
  TEST_ASSERT_EQUAL_UINT32(1, box.gen());
  TEST_ASSERT_TRUE(box.current(1));
  TEST_ASSERT_TRUE(listRecordValid(r));                            // kept for the boot table
  uint8_t sl[holofan::LIST_FAN_MAX];
  int n = -1;
  TEST_ASSERT_EQUAL_STRING("[list] starting id=bbcf7e57", fmt(box.answer(100, 9, sl, n)).c_str());
  uint32_t at = 0;
  TEST_ASSERT_FALSE(box.take(1, at));                              // already taken
  TEST_ASSERT_EQUAL(ListPut::WAITING, box.put(req(L3), 9, 200).kind);
  TEST_ASSERT_TRUE(box.finish(1, ListWhy::POWER, ListMcu::SAME));
  std::vector<uint8_t> to;
  expectLines({"[list] ended id=bbcf7e57 why=power pos=1/3 lap=1 mcu=same"}, lines(box, &to));
  TEST_ASSERT_EQUAL(7, to[0]);
  TEST_ASSERT_FALSE(listRecordValid(r));
  TEST_ASSERT_EQUAL_STRING("[list] none id=bbcf7e57 last=power", fmt(box.answer(300, 9, sl, n)).c_str());

  memset(&r, 0xA5, sizeof(r));                                     // what a power-up leaves
  box = ListMailbox();
  box.attach(&r, kLock);
  TEST_ASSERT_EQUAL_HEX32(0, r.magic);
  TEST_ASSERT_EQUAL(ListState::IDLE, box.state());
  TEST_ASSERT_EQUAL_UINT32(0, box.gen());
  TEST_ASSERT_FALSE(box.current(0));
  TEST_ASSERT_EQUAL_STRING("[list] none id=- last=-", fmt(box.answer(100, 9, sl, n)).c_str());
}

void test_every_call_takes_the_lock_once() {
  uint8_t sl[holofan::LIST_FAN_MAX];
  int n = 0;
  uint8_t pos = 0, count = 0;
  uint32_t at = 0;
  ListReport r;
  auto once = [](int before) { TEST_ASSERT_EQUAL(before + 1, g_takes); };
  int t = g_takes; uint32_t gen = g_box.put(req(L3), 7, 1000).gen; once(t);
  t = g_takes; g_box.take(gen, at); once(t);
  pool(g_box, POOL3, sizeof(POOL3));
  ListReport c{ListKind::CLIP, 0, 1, 0, 0, 1, 3, 21, 0, 1, 0, 100};
  t = g_takes; g_box.commit(gen, ListProgress{0, 1, 1, 1, 5400, ListState::PLAYING}, &c); once(t);
  t = g_takes; g_box.answer(1100, 9, sl, n); once(t);
  t = g_takes; g_box.statusField(pos, count); once(t);
  t = g_takes; g_box.peekReport(r, sl, n); once(t);
  t = g_takes; g_box.popReport(); once(t);
  t = g_takes; g_box.current(gen); once(t);
  t = g_takes; g_box.gen(); once(t);
  t = g_takes; g_box.state(); once(t);
  t = g_takes; g_box.dropped(); once(t);
  t = g_takes; g_box.finish(gen, ListWhy::FAILED); once(t);
  t = g_takes; g_box.cancel(ListWhy::HLFF); once(t);
  gen = g_box.put(req(L3), 7, 2000).gen;
  t = g_takes; g_box.refuse(gen, ListRefuse::BUSY); once(t);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_format_every_kind);
  RUN_TEST(test_format_two_digit_slots_early_and_hex);
  RUN_TEST(test_clamp_ms_and_next);
  RUN_TEST(test_longest_lines_fit);
  RUN_TEST(test_put_new_waiting_already);
  RUN_TEST(test_another_list_ends_the_old_one_to_its_starter);
  RUN_TEST(test_take_writes_the_request_into_the_record);
  RUN_TEST(test_cancel_untaken_and_taken);
  RUN_TEST(test_refuse_untaken_and_none_answer);
  RUN_TEST(test_refuse_after_take_clears_the_record);
  RUN_TEST(test_answer_starting_and_playing);
  RUN_TEST(test_full_ring_drops_the_oldest);
  RUN_TEST(test_pop_after_the_peeked_record_was_dropped_pops_nothing);
  RUN_TEST(test_started_reads_its_skips_from_the_record);
  RUN_TEST(test_started_of_a_replaced_list_is_dropped);
  RUN_TEST(test_stale_commit_changes_nothing);
  RUN_TEST(test_commit_refuses_a_progress_outside_the_record);
  RUN_TEST(test_finish_ends_with_the_runners_reason);
  RUN_TEST(test_attach_with_valid_and_invalid_record);
  RUN_TEST(test_every_call_takes_the_lock_once);
  return UNITY_END();
}
