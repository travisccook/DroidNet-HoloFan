#include <unity.h>
#include <stdio.h>
#include <string.h>
#include <initializer_list>
#include "command.h"
#include "ClipList.h"
#include "LiftCommands.h"

using namespace holofan;

void setUp() {}
void tearDown() {}

static void expect(const char* line, CmdType t, int p) {
  Cmd c;
  TEST_ASSERT_TRUE(parseCommand(line, c));
  TEST_ASSERT_EQUAL((int)t, (int)c.type);
  TEST_ASSERT_EQUAL(p, c.param);
}

void test_power()      { expect("#HLF1", CmdType::POWER_ON, 0); expect("#HLF0", CmdType::POWER_OFF, 0); }
void test_play_index() { expect("#HLFG3", CmdType::PLAY_INDEX, 3); expect("#HLFG12", CmdType::PLAY_INDEX, 12); }
void test_transport()  { expect("#HLFP", CmdType::PAUSE, 0); expect("#HLFN", CmdType::NEXT, 0); expect("#HLFR", CmdType::PREV, 0); }
void test_levels()     { expect("#HLFB2", CmdType::BRIGHTNESS, 2); expect("#HLFV3", CmdType::VOLUME, 3); }
void test_mute()       { expect("#HLFM", CmdType::MUTE, 0); expect("#HLFU", CmdType::UNMUTE, 0); }
void test_loop_sw()    { expect("#HLFLA", CmdType::LOOP, 1); expect("#HLFLO", CmdType::LOOP, 0);
                         expect("#HLFW1", CmdType::SWITCHER, 1); expect("#HLFW0", CmdType::SWITCHER, 0); }
void test_status()     { expect("#HLFS", CmdType::STATUS, 0); expect("#HLFD", CmdType::CATALOG_DUMP, 0); expect("#HLFC", CmdType::CATALOG_REFRESH, 0); }

void test_diag_query() { Cmd c; TEST_ASSERT_TRUE(parseCommand("#HLFQ", c)); TEST_ASSERT_EQUAL((int)CmdType::DIAG, (int)c.type); }
void test_bad_level_fails()    { Cmd c; TEST_ASSERT_FALSE(parseCommand("#HLFB9", c)); TEST_ASSERT_FALSE(parseCommand("#HLFV0", c)); }
void test_bad_index_fails()    { Cmd c; TEST_ASSERT_FALSE(parseCommand("#HLFG0", c)); }
// #HLFY<r><seconds> (bench, 0.9.4): volume 3 for 10-300 s with the
// radio on (r=1) or off (r=0); param = r * 1000 + seconds.
void test_loud_test() {
  expect("#HLFY060", CmdType::LOUD_TEST, 60);
  expect("#HLFY1120", CmdType::LOUD_TEST, 1120);
  expect("#HLFY010", CmdType::LOUD_TEST, 10);
  expect("#HLFY1300", CmdType::LOUD_TEST, 1300);
  expect("#HLFY2300", CmdType::LOUD_TEST, 2300);     // r=2 (0.9.6): receiver on, no transmit
}
void test_bad_loud_test_fails() {
  Cmd c;
  TEST_ASSERT_FALSE(parseCommand("#HLFY", c));
  TEST_ASSERT_FALSE(parseCommand("#HLFY0", c));
  TEST_ASSERT_FALSE(parseCommand("#HLFY09", c));      // under 10 s
  TEST_ASSERT_FALSE(parseCommand("#HLFY0301", c));    // over 300 s
  TEST_ASSERT_FALSE(parseCommand("#HLFY360", c));     // r is 0, 1 or 2
  TEST_ASSERT_FALSE(parseCommand("#HLFY060x", c));
  TEST_ASSERT_FALSE(parseCommand("#HLFY01000", c));
}
// #HLFE<lo><hi><seconds> (bench, 0.9.6): sag meter over brownout levels
// lo..hi (3-7 since 0.9.7) for 10-300 s; param = lo * 10000 + hi * 1000 + seconds.
void test_sag_meter() {
  expect("#HLFE36300", CmdType::SAG_METER, 36300);
  expect("#HLFE7710", CmdType::SAG_METER, 77010);
  expect("#HLFE3760", CmdType::SAG_METER, 37060);
}
// #HLFJ<lo><hi><dBm> (bench, 0.9.7): TX dip probe over levels lo..hi (3-7) at
// TX power 2-20 dBm (two digits); param = lo * 10000 + hi * 1000 + dBm.
void test_tx_probe() {
  expect("#HLFJ3720", CmdType::TX_PROBE, 37020);
  expect("#HLFJ5502", CmdType::TX_PROBE, 55002);
  expect("#HLFJ4611", CmdType::TX_PROBE, 46011);
}
void test_bad_tx_probe_fails() {
  Cmd c;
  TEST_ASSERT_FALSE(parseCommand("#HLFJ", c));
  TEST_ASSERT_FALSE(parseCommand("#HLFJ37", c));
  TEST_ASSERT_FALSE(parseCommand("#HLFJ372", c));       // two digits of dBm
  TEST_ASSERT_FALSE(parseCommand("#HLFJ3701", c));      // under 2 dBm
  TEST_ASSERT_FALSE(parseCommand("#HLFJ3721", c));      // over 20 dBm
  TEST_ASSERT_FALSE(parseCommand("#HLFJ2720", c));      // no level 2 (3.27 V: next to the supply)
  TEST_ASSERT_FALSE(parseCommand("#HLFJ7320", c));      // lo above hi
  TEST_ASSERT_FALSE(parseCommand("#HLFJ37200", c));
}
void test_bad_sag_meter_fails() {
  Cmd c;
  TEST_ASSERT_FALSE(parseCommand("#HLFE", c));
  TEST_ASSERT_FALSE(parseCommand("#HLFE3", c));
  TEST_ASSERT_FALSE(parseCommand("#HLFE36", c));
  TEST_ASSERT_FALSE(parseCommand("#HLFE3609", c));     // under 10 s
  TEST_ASSERT_FALSE(parseCommand("#HLFE36301", c));    // over 300 s
  TEST_ASSERT_FALSE(parseCommand("#HLFE16060", c));    // no level 1
  TEST_ASSERT_FALSE(parseCommand("#HLFE27060", c));    // no level 2 (0.9.7)
  TEST_ASSERT_FALSE(parseCommand("#HLFE38060", c));    // no level 8
  TEST_ASSERT_FALSE(parseCommand("#HLFE63060", c));    // lo above hi
  TEST_ASSERT_FALSE(parseCommand("#HLFE3660x", c));
  TEST_ASSERT_FALSE(parseCommand("#HLFE361000", c));
}
// #HLFK<ss> (bench, 0.9.8): mesh heartbeat period ss seconds (02-50), 00 = the default.
void test_heartbeat_knob() {
  expect("#HLFK07", CmdType::HEARTBEAT, 7);
  expect("#HLFK25", CmdType::HEARTBEAT, 25);
  expect("#HLFK00", CmdType::HEARTBEAT, 0);
}
void test_bad_heartbeat_knob_fails() {
  Cmd c;
  TEST_ASSERT_FALSE(parseCommand("#HLFK", c));
  TEST_ASSERT_FALSE(parseCommand("#HLFK7", c));
  TEST_ASSERT_FALSE(parseCommand("#HLFK01", c));
  TEST_ASSERT_FALSE(parseCommand("#HLFK26", c));      // review: one lost beat must fit a WCB's offline window
  TEST_ASSERT_FALSE(parseCommand("#HLFK070", c));
}
// #HLFA<0|1> (0.9.9, Bluetooth is not needed on the mesh): the MCU's Bluetooth off/on, saved.
void test_bluetooth() {
  expect("#HLFA0", CmdType::BLUETOOTH, 0);
  expect("#HLFA1", CmdType::BLUETOOTH, 1);
}
void test_bad_bluetooth_fails() {
  Cmd c;
  TEST_ASSERT_FALSE(parseCommand("#HLFA", c));
  TEST_ASSERT_FALSE(parseCommand("#HLFA2", c));
  TEST_ASSERT_FALSE(parseCommand("#HLFA10", c));
}
// #HLFO<dd> (0.9.10): mesh TX power dd dBm (02-20, two digits), 00 = the default; saved.
void test_tx_power() {
  expect("#HLFO02", CmdType::TX_POWER, 2);
  expect("#HLFO08", CmdType::TX_POWER, 8);
  expect("#HLFO20", CmdType::TX_POWER, 20);
  expect("#HLFO00", CmdType::TX_POWER, 0);
}
void test_bad_tx_power_fails() {
  Cmd c;
  TEST_ASSERT_FALSE(parseCommand("#HLFO", c));
  TEST_ASSERT_FALSE(parseCommand("#HLFO8", c));        // two digits, as #HLFK
  TEST_ASSERT_FALSE(parseCommand("#HLFO01", c));       // the radio's floor is 2 dBm
  TEST_ASSERT_FALSE(parseCommand("#HLFO21", c));
  TEST_ASSERT_FALSE(parseCommand("#HLFO080", c));
  TEST_ASSERT_FALSE(parseCommand("#HLFO-8", c));
  TEST_ASSERT_FALSE(parseCommand("#HLFO1x", c));
}
// There is no volume cap any more: #HLFH is not a command.
void test_volume_cap_command_is_gone() {
  Cmd c;
  TEST_ASSERT_FALSE(parseCommand("#HLFH2", c));
  TEST_ASSERT_FALSE(parseCommand("#HLFH3", c));
}
// #HLFT<NN>: play the clip whose name starts with NN- or NN_ (one or two digits, 0-99).
void test_play_slot() {
  expect("#HLFT03", CmdType::PLAY_SLOT, 3);
  expect("#HLFT7", CmdType::PLAY_SLOT, 7);
  expect("#HLFT00", CmdType::PLAY_SLOT, 0);
  expect("#HLFT99", CmdType::PLAY_SLOT, 99);
}
void test_bad_slot_fails() {
  Cmd c;
  TEST_ASSERT_FALSE(parseCommand("#HLFT", c));
  TEST_ASSERT_FALSE(parseCommand("#HLFT100", c));
  TEST_ASSERT_FALSE(parseCommand("#HLFTx", c));
  TEST_ASSERT_FALSE(parseCommand("#HLFT1a", c));
  TEST_ASSERT_FALSE(parseCommand("#HLFT-1", c));
}
void test_bad_loop_fails()     { Cmd c; TEST_ASSERT_FALSE(parseCommand("#HLFLX", c)); }

static void reject(const char* line) {
  Cmd c;
  TEST_ASSERT_FALSE_MESSAGE(parseCommand(line, c), line);
}

// Review 2026-11: every command is the whole line. The commands without an
// argument took any text after the letter, and G, B, V, L and W stopped
// reading at the first character they did not know.
void test_no_argument_commands_take_nothing_after() {
  static const char* const BARE[] = {"#HLF1", "#HLF0", "#HLFP", "#HLFN", "#HLFR", "#HLFM", "#HLFU", "#HLFC", "#HLFD",
                                     "#HLFS", "#HLFQ"};
  for (const char* b : BARE) {
    Cmd c;
    TEST_ASSERT_TRUE_MESSAGE(parseCommand(b, c), b);
    char line[16];
    for (const char* tail : {"x", "0", "1", " ", " 1", "omething"}) {
      snprintf(line, sizeof(line), "%s%s", b, tail);
      reject(line);
    }
  }
  reject("#HLFSomething");
  reject("#HLFPxyz");
  reject("#HLF10");
}

void test_numbers_are_digits_only_to_the_end() {
  for (const char* line : {"#HLFV3x", "#HLFV 2", "#HLFV+2", "#HLFV-2", "#HLFV02", "#HLFV22", "#HLFV", "#HLFV2 ",
                           "#HLFV2.0", "#HLFV4"})
    reject(line);
  for (const char* line : {"#HLFB02", "#HLFB2x", "#HLFB 2", "#HLFB+2", "#HLFB", "#HLFB12", "#HLFB0"}) reject(line);
  for (const char* line : {"#HLFG2abc", "#HLFG 2", "#HLFG+2", "#HLFG-2", "#HLFG", "#HLFG2 ", "#HLFG1.5", "#HLFG0",
                           "#HLFG00", "#HLFG1000", "#HLFGx"})
    reject(line);
  expect("#HLFG1", CmdType::PLAY_INDEX, 1);
  expect("#HLFG32", CmdType::PLAY_INDEX, 32);
  expect("#HLFG03", CmdType::PLAY_INDEX, 3);        // leading zeros as #HLFT takes them
  expect("#HLFG999", CmdType::PLAY_INDEX, 999);     // past the card's clips: err=badindex, from the controller
  for (int v = 1; v <= 3; v++) {
    char line[8];
    snprintf(line, sizeof(line), "#HLFV%d", v);
    expect(line, CmdType::VOLUME, v);
    snprintf(line, sizeof(line), "#HLFB%d", v);
    expect(line, CmdType::BRIGHTNESS, v);
  }
}

void test_loop_and_switcher_take_one_character() {
  for (const char* line : {"#HLFLAx", "#HLFLOO", "#HLFLA ", "#HLFL", "#HLFLa", "#HLFLAll", "#HLFW1x", "#HLFW10",
                           "#HLFW01", "#HLFW", "#HLFW2", "#HLFW 1", "#HLFWon"})
    reject(line);
}
void test_wrong_prefix_fails() { Cmd c; TEST_ASSERT_FALSE(parseCommand("#HLU", c)); TEST_ASSERT_FALSE(parseCommand("garbage", c)); TEST_ASSERT_FALSE(parseCommand("#HLF", c)); }

// Clip lists (0.9.22): the #HLFH grammar, the list id, the play time and the
// end rule. The vectors are the contract's (C2 section 11).
void test_list_start_vector_8_entries() {
  ListRequest r;
  TEST_ASSERT_TRUE(parseListStart("#HLFH60210120160290100096150150300110130153390200010100", r));
  TEST_ASSERT_EQUAL(8, r.count); TEST_ASSERT_EQUAL(60, r.early);
  TEST_ASSERT_EQUAL(21, r.slot[0]); TEST_ASSERT_EQUAL(120, r.frames[0]);
  TEST_ASSERT_EQUAL(1, r.slot[7]); TEST_ASSERT_EQUAL(100, r.frames[7]);
  TEST_ASSERT_EQUAL_HEX32(0x384e743d, r.id);
  TEST_ASSERT_EQUAL_UINT32(5400, listPlayMs(r.frames[0], r.early));
}
void test_list_start_vectors_short_repeat_and_30() {
  ListRequest r;
  TEST_ASSERT_TRUE(parseListStart("#HLFH60000020", r));
  TEST_ASSERT_EQUAL(1, r.count); TEST_ASSERT_EQUAL_HEX32(0x3451e606, r.id);
  TEST_ASSERT_EQUAL_UINT32(400, listPlayMs(20, 60));
  TEST_ASSERT_TRUE(parseListStart("#HLFH45101234101234", r));
  TEST_ASSERT_EQUAL(10, r.slot[1]); TEST_ASSERT_EQUAL_HEX32(0xda495a9f, r.id);
  char line[200] = "#HLFH60";
  for (int s = 0; s < 30; s++) snprintf(line + strlen(line), 8, "%02d9999", s);
  TEST_ASSERT_EQUAL(187, (int)strlen(line));
  TEST_ASSERT_TRUE(parseListStart(line, r));
  TEST_ASSERT_EQUAL(30, r.count); TEST_ASSERT_EQUAL_HEX32(0x08c2ab06, r.id);
  strcat(line, "309999");                                              // 31 entries
  TEST_ASSERT_FALSE(parseListStart(line, r));
}
void test_list_start_not_commands() {
  ListRequest r;
  const char* bad[] = {"#HLFH60", "#HLFH6021012", "#HLFH60210019", "#HLFH6021012x", "#HLFH 60210120",
                       "#HLFH6021 0120", "#hlfh60210120", "#HLFH602101200", "#HLFH60210120x", "#HLFH6021010000"};
  for (const char* b : bad) TEST_ASSERT_FALSE_MESSAGE(parseListStart(b, r), b);
  Cmd c;
  TEST_ASSERT_FALSE(parseCommand("#HLFH60210120", c));                  // never a parseCommand command
  TEST_ASSERT_FALSE(parseCommand("#HLFH2", c));
}
void test_list_start_through_normalize_line() {
  ListRequest r;
  char a[] = "#HLFH60210120 ", b[] = "#HLFH60210120\r\n";
  TEST_ASSERT_TRUE(parseListStart(lift::normalizeLine(a), r)); TEST_ASSERT_EQUAL_HEX32(0x453b048a, r.id);
  TEST_ASSERT_TRUE(parseListStart(lift::normalizeLine(b), r)); TEST_ASSERT_EQUAL_HEX32(0x453b048a, r.id);
  TEST_ASSERT_EQUAL(1, r.count); TEST_ASSERT_EQUAL(21, r.slot[0]); TEST_ASSERT_EQUAL(120, r.frames[0]);
}
void test_play_ms_never_negative() {
  TEST_ASSERT_EQUAL_UINT32(10, listPlayMs(20, 99));                   // 1000 - 990
  TEST_ASSERT_EQUAL_UINT32(499950, listPlayMs(9999, 0));
  TEST_ASSERT_EQUAL_UINT32(0, listPlayMs(10, 99));                    // outside the grammar: 500 - 990 -> 0
}
void test_stop_and_info_are_whole_lines() {
  TEST_ASSERT_TRUE(isListStop("#HLFF")); TEST_ASSERT_FALSE(isListStop("#HLFF1"));
  TEST_ASSERT_TRUE(isListInfo("#HLFI")); TEST_ASSERT_FALSE(isListInfo("#HLFI0"));
  TEST_ASSERT_FALSE(isListStop("#hlff"));
}
void test_every_action_ends_the_list_with_its_token() {
  struct { const char* line; const char* why; } ends[] = {
    {"#HLFT05", "#HLFT"}, {"#HLFG1", "#HLFG"}, {"#HLFN", "#HLFN"}, {"#HLFR", "#HLFR"}, {"#HLFP", "#HLFP"},
    {"#HLFLA", "#HLFLA"}, {"#HLFLO", "#HLFLO"}, {"#HLFW0", "#HLFW0"}, {"#HLFW1", "#HLFW1"}, {"#HLFB2", "#HLFB"},
    {"#HLFV2", "#HLFV"}, {"#HLFM", "#HLFM"}, {"#HLFU", "#HLFU"}, {"#HLFA1", "#HLFA"}, {"#HLFK05", "#HLFK"},
    {"#HLFO08", "#HLFO"}, {"#HLFC", "#HLFC"}, {"#HLFY130", "#HLFY"}, {"#HLFE3530", "#HLFE"},
    {"#HLFJ3508", "#HLFJ"}};
  for (auto& e : ends) {
    Cmd c;
    TEST_ASSERT_TRUE_MESSAGE(parseCommand(e.line, c), e.line);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(e.why, listWhyText(listEndFor(c)), e.line);
    TEST_ASSERT_TRUE(listEnds(c));
  }
}
void test_reads_and_relay_leave_the_list() {
  const char* on[] = {"#HLFS", "#HLFD", "#HLFQ", "#HLF1", "#HLF0"};
  for (const char* l : on) { Cmd c; TEST_ASSERT_TRUE(parseCommand(l, c)); TEST_ASSERT_FALSE_MESSAGE(listEnds(c), l); }
  TEST_ASSERT_FALSE(listEnds(Cmd(CmdType::LIST_START, 3)));
}
void test_raw_lines_end_only_when_they_may_change() {
  TEST_ASSERT_EQUAL(ListWhy::HLFX, listEndForRaw("t 05-A.bin"));
  TEST_ASSERT_EQUAL(ListWhy::HLFX, listEndForRaw("m 2"));
  const char* q[] = {"get_setting", "get_playinfo", "s", "md5 05-A.bin"};
  for (const char* l : q) TEST_ASSERT_EQUAL_MESSAGE(ListWhy::NONE, listEndForRaw(l), l);
}
void test_reason_and_refusal_texts() {
  TEST_ASSERT_EQUAL_STRING("maintenance", listWhyText(ListWhy::MAINTENANCE));
  TEST_ASSERT_EQUAL_STRING("refused", listWhyText(ListWhy::REFUSED));
  TEST_ASSERT_EQUAL_STRING("-", listWhyText(ListWhy::NONE));
  TEST_ASSERT_EQUAL_STRING("noslot", listRefuseText(ListRefuse::NOSLOT));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_diag_query);
  RUN_TEST(test_power);
  RUN_TEST(test_play_index);
  RUN_TEST(test_transport);
  RUN_TEST(test_levels);
  RUN_TEST(test_mute);
  RUN_TEST(test_loop_sw);
  RUN_TEST(test_status);
  RUN_TEST(test_bad_level_fails);
  RUN_TEST(test_bad_index_fails);
  RUN_TEST(test_play_slot);
  RUN_TEST(test_loud_test);
  RUN_TEST(test_bad_loud_test_fails);
  RUN_TEST(test_sag_meter);
  RUN_TEST(test_bad_sag_meter_fails);
  RUN_TEST(test_tx_probe);
  RUN_TEST(test_bad_tx_probe_fails);
  RUN_TEST(test_heartbeat_knob);
  RUN_TEST(test_bluetooth);
  RUN_TEST(test_bad_bluetooth_fails);
  RUN_TEST(test_bad_heartbeat_knob_fails);
  RUN_TEST(test_tx_power);
  RUN_TEST(test_bad_tx_power_fails);
  RUN_TEST(test_volume_cap_command_is_gone);
  RUN_TEST(test_bad_slot_fails);
  RUN_TEST(test_bad_loop_fails);
  RUN_TEST(test_no_argument_commands_take_nothing_after);
  RUN_TEST(test_numbers_are_digits_only_to_the_end);
  RUN_TEST(test_loop_and_switcher_take_one_character);
  RUN_TEST(test_wrong_prefix_fails);
  RUN_TEST(test_list_start_vector_8_entries);
  RUN_TEST(test_list_start_vectors_short_repeat_and_30);
  RUN_TEST(test_list_start_not_commands);
  RUN_TEST(test_list_start_through_normalize_line);
  RUN_TEST(test_play_ms_never_negative);
  RUN_TEST(test_stop_and_info_are_whole_lines);
  RUN_TEST(test_every_action_ends_the_list_with_its_token);
  RUN_TEST(test_reads_and_relay_leave_the_list);
  RUN_TEST(test_raw_lines_end_only_when_they_may_change);
  RUN_TEST(test_reason_and_refusal_texts);
  return UNITY_END();
}
