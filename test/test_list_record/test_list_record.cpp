#include <unity.h>
#include <string.h>
#include <type_traits>
#include "ListRecord.h"

using namespace fanlogic;
using holofan::LIST_LAP_MAX;

void setUp() {}
void tearDown() {}

static_assert(std::is_trivially_default_constructible<ListRecord>::value, "no member defaults in .noinit");
static_assert(sizeof(ListRecord) == 624, "record layout");

// A sealed record: list 21/100, 16/200, 10/60, 16/200 with early 60, from node
// 7. Slot 10 has no name in the pool, so entry 2 is skipped. Entry 1 plays
// (lap 2) and entry 3 goes next.
static ListRecord recA() {
  ListRecord r;
  memset(&r, 0, sizeof(r));
  r.id = 0xbbcf7e57u;
  r.starter = 7;
  r.early = 60;
  r.count = 4;
  const uint8_t slots[4] = {21, 16, 10, 16};
  const uint16_t frames[4] = {100, 200, 60, 200};
  for (int i = 0; i < 4; i++) {
    r.slot[i] = slots[i];
    r.frames[i] = frames[i];
  }
  static const char pool[] = "21-Imperial.bin\0" "16-Cantina.bin\0";
  memcpy(r.names, pool, sizeof(pool));                 // ends at an empty string
  r.cur = 1;
  r.lap = 2;
  r.next = 3;
  r.nextLap = 2;
  listRecordSeal(r);
  return r;
}

// .noinit after a power cycle: whatever was in RAM.
static ListRecord garbage() {
  ListRecord r;
  memset(&r, 0xA5, sizeof(r));
  return r;
}

void test_seal_valid_and_corruption() {
  ListRecord r = recA(); TEST_ASSERT_TRUE(listRecordValid(r));
  r.names[3] ^= 1; TEST_ASSERT_FALSE(listRecordValid(r));
  r = recA(); r.count = 0; listRecordSeal(r); TEST_ASSERT_FALSE(listRecordValid(r));
  r = recA(); r.next = 4; listRecordSeal(r); TEST_ASSERT_FALSE(listRecordValid(r));
  r = recA(); listRecordClear(r); TEST_ASSERT_FALSE(listRecordValid(r));
}

void test_seal_rejects_each_field_out_of_range() {
  ListRecord r = recA(); r.count = 31; listRecordSeal(r); TEST_ASSERT_FALSE(listRecordValid(r));
  r = recA(); r.early = 100; listRecordSeal(r); TEST_ASSERT_FALSE(listRecordValid(r));
  r = recA(); r.cur = 4; listRecordSeal(r); TEST_ASSERT_FALSE(listRecordValid(r));
  r = recA(); r.cur = LIST_NO_ENTRY; listRecordSeal(r); TEST_ASSERT_TRUE(listRecordValid(r));
  r = recA(); r.magic = 0x4C535430u; TEST_ASSERT_FALSE(listRecordValid(r));
  r = garbage(); TEST_ASSERT_FALSE(listRecordValid(r));
}

void test_names_kept_positions_and_skips() {
  ListRecord r = recA();
  TEST_ASSERT_EQUAL_STRING("16-Cantina.bin", listNameFor(r, 16)); TEST_ASSERT_NULL(listNameFor(r, 10));
  TEST_ASSERT_EQUAL(3, listKept(r));
  TEST_ASSERT_EQUAL(1, listPosOf(r, 0)); TEST_ASSERT_EQUAL(0, listPosOf(r, 2)); TEST_ASSERT_EQUAL(3, listPosOf(r, 3));
  uint8_t sk[30]; TEST_ASSERT_EQUAL(1, listSkipped(r, sk)); TEST_ASSERT_EQUAL(10, sk[0]);
}

void test_names_never_read_past_the_pool() {
  ListRecord r = recA();
  memset(r.names, 'x', sizeof(r.names));               // no NUL anywhere
  memcpy(r.names, "21-Imperial.bin", 16);              // one whole name, then a run to the end
  listRecordSeal(r);
  TEST_ASSERT_EQUAL_STRING("21-Imperial.bin", listNameFor(r, 21));
  TEST_ASSERT_NULL(listNameFor(r, 16));
  TEST_ASSERT_EQUAL(0, listPosOf(r, LIST_NO_ENTRY));
  TEST_ASSERT_EQUAL(0, listPosOf(r, -1));
  TEST_ASSERT_NULL(listNameFor(r, 121));               // not a slot
}

void test_next_kept_wraps_and_stops_counting_laps() {
  ListRecord r = recA(); uint16_t lap = 4;
  TEST_ASSERT_EQUAL(3, listNextKept(r, 1, lap)); TEST_ASSERT_EQUAL(4, lap);      // skips entry 2
  TEST_ASSERT_EQUAL(0, listNextKept(r, 3, lap)); TEST_ASSERT_EQUAL(5, lap);
  lap = LIST_LAP_MAX; listNextKept(r, 3, lap); TEST_ASSERT_EQUAL(LIST_LAP_MAX, lap);
}

void test_next_kept_from_before_the_first_entry_and_with_none_kept() {
  ListRecord r = recA(); uint16_t lap = 1;
  TEST_ASSERT_EQUAL(0, listNextKept(r, -1, lap)); TEST_ASSERT_EQUAL(1, lap);     // the first change: no wrap
  TEST_ASSERT_EQUAL(0, listNextKept(r, LIST_NO_ENTRY, lap)); TEST_ASSERT_EQUAL(1, lap);
  r.names[0] = 0; listRecordSeal(r);                                 // nothing kept
  TEST_ASSERT_EQUAL(-1, listNextKept(r, 1, lap)); TEST_ASSERT_EQUAL(1, lap);
  TEST_ASSERT_EQUAL(0, listKept(r));
  uint8_t sk[30]; TEST_ASSERT_EQUAL(3, listSkipped(r, sk));          // 21, 16, 10: each once, list order
  TEST_ASSERT_EQUAL(21, sk[0]); TEST_ASSERT_EQUAL(16, sk[1]); TEST_ASSERT_EQUAL(10, sk[2]);
}

void test_boot_table() {
  ListRecord r = recA();
  ListMcuView cur{true, true, false, true, "16-Cantina.bin"}, nxt{true, true, false, true, "16-Cantina.bin"};
  TEST_ASSERT_EQUAL(ListBoot::RESUME_CURRENT, listBootFor(r, false, cur));
  r.cur = 0; listRecordSeal(r);                                      // cur 21, next 16
  TEST_ASSERT_EQUAL(ListBoot::RESUME_NEXT, listBootFor(r, false, nxt));
  ListMcuView all{true, true, true, true, "16-Cantina.bin"}, other{true, true, false, true, "15-Holo.bin"};
  ListMcuView idle{true, true, false, false, "16-Cantina.bin"}, silent{false, false, false, false, ""};
  TEST_ASSERT_EQUAL(ListBoot::RESET, listBootFor(r, false, all));
  TEST_ASSERT_EQUAL(ListBoot::RESET, listBootFor(r, false, other));
  TEST_ASSERT_EQUAL(ListBoot::RESET, listBootFor(r, false, idle));
  TEST_ASSERT_EQUAL(ListBoot::RESET, listBootFor(r, false, silent));
  TEST_ASSERT_EQUAL(ListBoot::POWER_SAME, listBootFor(r, true, nxt));
  TEST_ASSERT_EQUAL(ListBoot::POWER_NEW, listBootFor(r, true, all));
  TEST_ASSERT_EQUAL(ListBoot::POWER_NOMCU, listBootFor(r, true, silent));
  r.names[0] = 0; listRecordSeal(r);                                 // never captured
  TEST_ASSERT_EQUAL(ListBoot::RESET, listBootFor(r, false, cur));
  listRecordClear(r); TEST_ASSERT_EQUAL(ListBoot::NONE, listBootFor(r, true, cur));
}

void test_boot_table_edges() {
  ListRecord r = recA();
  ListMcuView loopUnknown{true, false, false, true, "16-Cantina.bin"};
  ListMcuView noName{true, true, false, true, nullptr};
  ListMcuView prefix{true, true, false, true, "16-Cantina.bi"};
  TEST_ASSERT_EQUAL(ListBoot::RESET, listBootFor(r, false, loopUnknown));
  TEST_ASSERT_EQUAL(ListBoot::RESET, listBootFor(r, false, noName));
  TEST_ASSERT_EQUAL(ListBoot::RESET, listBootFor(r, false, prefix));  // the whole name, never a prefix
  r.cur = 0; r.next = 0; listRecordSeal(r);                          // both 21
  ListMcuView imp{true, true, false, true, "21-Imperial.bin"};
  TEST_ASSERT_EQUAL(ListBoot::RESUME_CURRENT, listBootFor(r, false, imp));      // cur first
  r.cur = LIST_NO_ENTRY; listRecordSeal(r);                          // a reset during entry 1's change
  TEST_ASSERT_EQUAL(ListBoot::RESUME_NEXT, listBootFor(r, false, imp));
  TEST_ASSERT_EQUAL(ListBoot::NONE, listBootFor(garbage(), false, imp));
}

void test_resume_due() {
  TEST_ASSERT_EQUAL_UINT32(1000, listResumeDue(1000, holofan::listPlayMs(1060, 60), 52));   // never after the restart
  TEST_ASSERT_EQUAL_UINT32(1000 + 29400 - 11 * 1011, listResumeDue(1000, holofan::listPlayMs(600, 60), 10));
}

void test_resume_due_across_the_clock_wrap() {
  TEST_ASSERT_EQUAL_UINT32(4000u - 1011u - 1u, listResumeDue(0xFFFFFFFFu, 4000, 0));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_seal_valid_and_corruption);
  RUN_TEST(test_seal_rejects_each_field_out_of_range);
  RUN_TEST(test_names_kept_positions_and_skips);
  RUN_TEST(test_names_never_read_past_the_pool);
  RUN_TEST(test_next_kept_wraps_and_stops_counting_laps);
  RUN_TEST(test_next_kept_from_before_the_first_entry_and_with_none_kept);
  RUN_TEST(test_boot_table);
  RUN_TEST(test_boot_table_edges);
  RUN_TEST(test_resume_due);
  RUN_TEST(test_resume_due_across_the_clock_wrap);
  return UNITY_END();
}
