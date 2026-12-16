#include <unity.h>
#include <algorithm>
#include <string>
#include <stdio.h>
#include <string.h>
#include "McuProto.h"

using namespace fanlogic;

void setUp() {}
void tearDown() {}

static int build(const char* cmd, const char* a0 = nullptr, const char* a1 = nullptr, char* out = nullptr) {
  static char buf[MCU_LINE_MAX];
  const char* args[2] = {a0, a1};
  int argc = a1 ? 2 : (a0 ? 1 : 0);
  return buildLine(cmd, args, argc, out ? out : buf, MCU_LINE_MAX);
}

void test_build_plain_and_with_args() {
  char out[MCU_LINE_MAX];
  TEST_ASSERT_EQUAL(12, build("get_setting", nullptr, nullptr, out));
  TEST_ASSERT_EQUAL_STRING("get_setting\n", out);
  TEST_ASSERT_EQUAL(14, build("t", "02-Name.bin", nullptr, out));
  TEST_ASSERT_EQUAL_STRING("t 02-Name.bin\n", out);
  TEST_ASSERT_EQUAL(4, build("k", "2", nullptr, out));
  TEST_ASSERT_EQUAL_STRING("k 2\n", out);
  build("w", "99_test.bin", "28800", out);
  TEST_ASSERT_EQUAL_STRING("w 99_test.bin 28800\n", out);
}

// The MCU's SD-card format command is 'v'. It must never be built, whatever follows.
void test_v_is_never_built() {
  TEST_ASSERT_EQUAL(-1, build("v"));
  TEST_ASSERT_EQUAL(-1, build("v", "x"));
  TEST_ASSERT_EQUAL(-1, build("vol"));
}

// An argument can never start a second line or split the framing.
void test_args_cannot_break_framing() {
  TEST_ASSERT_EQUAL(-1, build("t", "a\nv"));
  TEST_ASSERT_EQUAL(-1, build("t", "a\rb"));
  TEST_ASSERT_EQUAL(-1, build("t", "a b.bin"));
  TEST_ASSERT_EQUAL(-1, build("t", ""));
  TEST_ASSERT_EQUAL(-1, build("t", "\x01" "x.bin"));
  TEST_ASSERT_EQUAL(-1, build("t", "caf\xC3\xA9.bin"));   // non-ASCII
  TEST_ASSERT_EQUAL(-1, build("t", "ok.bin", "\n"));
}

// md5 (read-only) is on the #HLFX allowlist: digits after the first letter.
void test_build_command_with_digits() {
  char out[MCU_LINE_MAX];
  TEST_ASSERT_EQUAL(16, build("md5", "02-Name.bin", nullptr, out));
  TEST_ASSERT_EQUAL_STRING("md5 02-Name.bin\n", out);
  TEST_ASSERT_EQUAL(-1, build("5md"));
  TEST_ASSERT_EQUAL(-1, build("v5"));
}

void test_bad_commands_refused() {
  TEST_ASSERT_EQUAL(-1, build(""));
  TEST_ASSERT_EQUAL(-1, build("G"));          // upper case
  TEST_ASSERT_EQUAL(-1, build("t\n"));
  TEST_ASSERT_EQUAL(-1, build("get setting"));
  char out[MCU_LINE_MAX];
  const char* args[1] = {"x.bin"};
  TEST_ASSERT_EQUAL(-1, buildLine("t", args, -1, out, sizeof(out)));
}

void test_too_long_refused() {
  char longName[80];
  memset(longName, 'a', 75);
  strcpy(longName + 75, ".bin");                          // 79 chars + "t " + "\n" = 82
  char out[MCU_LINE_MAX];
  const char* args[1] = {longName};
  TEST_ASSERT_EQUAL(82, buildLine("t", args, 1, out, sizeof(out)));
  TEST_ASSERT_EQUAL(-1, buildLine("t", args, 1, out, 82));  // no room for the NUL
  char small[4];
  TEST_ASSERT_EQUAL(-1, buildLine("get_setting", nullptr, 0, small, sizeof(small)));
}

void test_clip_names() {
  TEST_ASSERT_TRUE(isClipName("02-Name.bin"));
  TEST_ASSERT_TRUE(isClipName("x.bin"));
  TEST_ASSERT_FALSE(isClipName(".bin"));
  TEST_ASSERT_FALSE(isClipName("02-Name.BIN"));
  TEST_ASSERT_FALSE(isClipName("02 Name.bin"));
  TEST_ASSERT_FALSE(isClipName("mculog:pause."));
  TEST_ASSERT_FALSE(isClipName(""));
  TEST_ASSERT_FALSE(isClipName("a^b.bin"));    // '^' is the mesh reply delimiter
  char n64[70];
  memset(n64, 'a', 60); strcpy(n64 + 60, ".bin");          // 64 chars: one too many
  TEST_ASSERT_FALSE(isClipName(n64));
  n64[59] = '\0'; strcat(n64, ".bin");                     // 63 chars
  TEST_ASSERT_TRUE(isClipName(n64));
}

// Captured on hardware: "setting on all 2 3 164 F-S12".
void test_parse_setting() {
  Settings s;
  TEST_ASSERT_TRUE(parseSetting("mculog:boot\nsetting on all 2 3 164 F-S12\n", s));
  TEST_ASSERT_TRUE(s.ble);
  TEST_ASSERT_TRUE(s.loopAll);
  TEST_ASSERT_EQUAL(2, s.brightness);
  TEST_ASSERT_EQUAL(3, s.volume);
  TEST_ASSERT_EQUAL(164, s.angle);
  TEST_ASSERT_EQUAL_STRING("F-S12", s.model);
  TEST_ASSERT_TRUE(parseSetting("setting off one 1 1 0 F-S12\r\n", s));
  TEST_ASSERT_FALSE(s.ble);
  TEST_ASSERT_FALSE(s.loopAll);
}

void test_parse_setting_rejects_partial() {
  Settings s;
  s.brightness = 9;
  TEST_ASSERT_FALSE(parseSetting("", s));
  TEST_ASSERT_FALSE(parseSetting(nullptr, s));
  TEST_ASSERT_FALSE(parseSetting("setting on all 2 3", s));
  TEST_ASSERT_FALSE(parseSetting("setting on all two 3 164 F-S12", s));
  TEST_ASSERT_FALSE(parseSetting("setting on all 2 3 164\nF-S12", s));   // fields split across lines
  TEST_ASSERT_EQUAL(9, s.brightness);                                   // untouched on failure
}

// Captured on hardware: PlayInfo "02-Name.bin" playing 8 24.
void test_parse_playinfo() {
  PlayInfo p;
  TEST_ASSERT_TRUE(parsePlayInfo("PlayInfo \"02-Name.bin\" playing 8 24\n", p));
  TEST_ASSERT_EQUAL_STRING("02-Name.bin", p.name);
  TEST_ASSERT_TRUE(p.playing);
  TEST_ASSERT_EQUAL(8, p.progress);
  TEST_ASSERT_EQUAL(24, p.total);
  TEST_ASSERT_TRUE(parsePlayInfo("mculog:pause.\nPlayInfo 03-Name.bin pause 19 24", p));
  TEST_ASSERT_EQUAL_STRING("03-Name.bin", p.name);
  TEST_ASSERT_FALSE(p.playing);
}

void test_parse_playinfo_quoted_name_with_space() {
  PlayInfo p;
  TEST_ASSERT_TRUE(parsePlayInfo("PlayInfo \"My clip.bin\" playing 8 24\n", p));
  TEST_ASSERT_EQUAL_STRING("My clip.bin", p.name);
  TEST_ASSERT_TRUE(p.playing);
  TEST_ASSERT_EQUAL(8, p.progress);
  TEST_ASSERT_EQUAL(24, p.total);
}

// Idle: the MCU reports an empty quoted name.
void test_parse_playinfo_empty_name() {
  PlayInfo p;
  TEST_ASSERT_TRUE(parsePlayInfo("PlayInfo \"\" stop 0 0\n", p));
  TEST_ASSERT_EQUAL_STRING("", p.name);
  TEST_ASSERT_FALSE(p.playing);
  TEST_ASSERT_EQUAL(0, p.total);
}

void test_parse_playinfo_rejects_partial() {
  PlayInfo p;
  TEST_ASSERT_FALSE(parsePlayInfo("PlayInfo \"02-Name.bin\" playing 8", p));
  TEST_ASSERT_FALSE(parsePlayInfo("mculog:pause.", p));
  TEST_ASSERT_FALSE(parsePlayInfo("PlayInfo", p));
}

// Captured on hardware: four names, one per line. 0.9.23: the catalog
// refresh reads it with IndexFinder (no names kept, no count cap).
static int countNames(const char* listing, const char* want, int& position) {
  IndexFinder f(0, want);
  f.feed(listing, strlen(listing));
  f.finish();
  position = f.position();
  return f.count();
}

void test_parse_list() {
  int pos = 0;
  TEST_ASSERT_EQUAL(4, countNames("02-Name.bin\n03-Name.bin\n04-Name.bin\n05-Name.bin", "05-Name.bin", pos));
  TEST_ASSERT_EQUAL(4, pos);
  TEST_ASSERT_EQUAL(2, countNames("mculog:list\r\n\r\n02-Name.bin\r\nDCIM recv file list\r\n03-Name.bin\r\n", "03-Name.bin", pos));
  TEST_ASSERT_EQUAL(2, pos);
  TEST_ASSERT_EQUAL(0, countNames("", "02-Name.bin", pos));
  TEST_ASSERT_EQUAL(0, pos);
}

// The 32-name catalog is gone: every clip name counts.
void test_parse_list_has_no_cap() {
  std::string buf;
  for (int i = 0; i < 40; i++) {
    char line[24];
    snprintf(line, sizeof(line), "%02d-Clip.bin\n", i);
    buf += line;
  }
  int pos = 0;
  TEST_ASSERT_EQUAL(40, countNames(buf.c_str(), "39-Clip.bin", pos));
  TEST_ASSERT_EQUAL(40, pos);
}

void test_raw_mesh_allowlist() {
  TEST_ASSERT_TRUE(rawMeshAllowed("t"));
  TEST_ASSERT_TRUE(rawMeshAllowed("get_playinfo"));
  TEST_ASSERT_TRUE(rawMeshAllowed("g"));
  TEST_ASSERT_FALSE(rawMeshAllowed("v"));     // SD format
  TEST_ASSERT_FALSE(rawMeshAllowed("u"));     // delete
  TEST_ASSERT_FALSE(rawMeshAllowed("w"));     // upload/create
  TEST_ASSERT_FALSE(rawMeshAllowed("y"));     // set clock
  TEST_ASSERT_FALSE(rawMeshAllowed(""));
  TEST_ASSERT_FALSE(rawMeshAllowed(nullptr));
  TEST_ASSERT_FALSE(rawMeshAllowed("tt"));
}

// The whole #HLFX line: the volume command only with a level the MCU knows, 1-3.
void test_raw_mesh_line_volume_levels() {
  TEST_ASSERT_TRUE(rawMeshLineAllowed("m 1"));
  TEST_ASSERT_TRUE(rawMeshLineAllowed("m 2"));
  TEST_ASSERT_TRUE(rawMeshLineAllowed("m 3"));
  TEST_ASSERT_FALSE(rawMeshLineAllowed("m 9"));
  TEST_ASSERT_FALSE(rawMeshLineAllowed("m 0"));
  TEST_ASSERT_FALSE(rawMeshLineAllowed("m"));
  TEST_ASSERT_FALSE(rawMeshLineAllowed("m x"));
  TEST_ASSERT_FALSE(rawMeshLineAllowed("m 2 3"));
  TEST_ASSERT_FALSE(rawMeshLineAllowed("m 2x"));
  TEST_ASSERT_TRUE(rawMeshLineAllowed("  m 2"));
}

// Review 2026-11: the allowlist read the whole line, then the line was cut
// to the queue's MCU_LINE_MAX - 1 characters: a line that does not fit is refused.
void test_raw_line_longer_than_the_queue_is_refused() {
  std::string fits = "t " + std::string(MCU_LINE_MAX - 3, 'a');           // MCU_LINE_MAX - 1 characters
  TEST_ASSERT_EQUAL(MCU_LINE_MAX - 1, fits.size());
  TEST_ASSERT_TRUE(rawLineFits(fits.c_str()));
  TEST_ASSERT_TRUE(rawMeshLineAllowed(fits.c_str()));
  std::string over = fits + "a";
  TEST_ASSERT_FALSE(rawLineFits(over.c_str()));
  TEST_ASSERT_FALSE(rawMeshLineAllowed(over.c_str()));
  // Cut at MCU_LINE_MAX - 1 this would have been "m 3": volume 3 from a line that is not one.
  std::string padded = std::string(MCU_LINE_MAX - 4, ' ') + "m 3";
  TEST_ASSERT_TRUE(rawMeshLineAllowed(padded.c_str()));
  TEST_ASSERT_FALSE(rawMeshLineAllowed((padded + "3").c_str()));          // "m 33" anyway
  TEST_ASSERT_FALSE(rawMeshLineAllowed((" " + padded).c_str()));          // too long, though "m 3" is allowed
  std::string spaced = "t 03-Rings.bin" + std::string(MCU_LINE_MAX, ' ') + "x";
  TEST_ASSERT_FALSE(rawMeshLineAllowed(spaced.c_str()));
  TEST_ASSERT_FALSE(rawLineFits(nullptr));
  TEST_ASSERT_TRUE(rawLineFits(""));
}

void test_raw_mesh_line_other_commands() {
  TEST_ASSERT_TRUE(rawMeshLineAllowed("t 03-Rings.bin"));
  TEST_ASSERT_TRUE(rawMeshLineAllowed("get_playinfo"));
  TEST_ASSERT_TRUE(rawMeshLineAllowed("k 3"));
  TEST_ASSERT_FALSE(rawMeshLineAllowed("v"));
  TEST_ASSERT_FALSE(rawMeshLineAllowed("u 03-Rings.bin"));
  TEST_ASSERT_FALSE(rawMeshLineAllowed("mm 1"));
  TEST_ASSERT_FALSE(rawMeshLineAllowed(""));
  TEST_ASSERT_FALSE(rawMeshLineAllowed(nullptr));
}

// Unsolicited MCU output (0.9.2): only complete "mculog:" lines are kept,
// printable, in arrival order, at most McuLogLines::QUEUE waiting.
static std::string takeLog(McuLogLines& m) {
  char out[McuLogLines::MAX_CHARS + 1];
  return m.take(out, sizeof(out)) ? std::string(out) : std::string("<none>");
}
static void feedStr(McuLogLines& m, const char* s) { m.feed((const uint8_t*)s, strlen(s)); }

void test_mcu_log_keeps_mculog_lines() {
  McuLogLines m;
  feedStr(m, "mculog:play file.\n");
  TEST_ASSERT_EQUAL_STRING("mculog:play file.", takeLog(m).c_str());
  TEST_ASSERT_EQUAL_STRING("<none>", takeLog(m).c_str());
}

void test_mcu_log_line_split_across_reads() {
  McuLogLines m;
  feedStr(m, "mcu");
  TEST_ASSERT_EQUAL_STRING("<none>", takeLog(m).c_str());
  feedStr(m, "log:abc\r\n");
  TEST_ASSERT_EQUAL_STRING("mculog:abc", takeLog(m).c_str());
}

void test_mcu_log_drops_replies_and_noise() {
  McuLogLines m;
  feedStr(m, "PlayInfo \"04-Beeps.bin\" playing 1 2\nsetting on all 2 2 164 F-S12\n03-Rings.bin\n\x18\xc0\x95\n");
  TEST_ASSERT_EQUAL_STRING("<none>", takeLog(m).c_str());
}

void test_mcu_log_sanitized_and_cut() {
  McuLogLines m;
  feedStr(m, "mculog:a\x01" "b^c\n");
  TEST_ASSERT_EQUAL_STRING("mculog:a.b.c", takeLog(m).c_str());
  std::string longLine = "mculog:" + std::string(100, 'x') + "\nmculog:next\n";
  feedStr(m, longLine.c_str());
  std::string first = takeLog(m);
  TEST_ASSERT_EQUAL(McuLogLines::MAX_CHARS, first.size());
  TEST_ASSERT_EQUAL_STRING("mculog:next", takeLog(m).c_str());
}

void test_mcu_log_queue_keeps_oldest_and_counts_drops() {
  McuLogLines m;
  for (int i = 0; i < McuLogLines::QUEUE + 2; i++) {
    std::string l = "mculog:" + std::to_string(i) + "\n";
    feedStr(m, l.c_str());
  }
  TEST_ASSERT_EQUAL_UINT32(2, m.dropped());
  for (int i = 0; i < McuLogLines::QUEUE; i++)
    TEST_ASSERT_EQUAL_STRING(("mculog:" + std::to_string(i)).c_str(), takeLog(m).c_str());
  TEST_ASSERT_EQUAL_STRING("<none>", takeLog(m).c_str());
}

// #HLFT<NN> (0.9.3): the first listed clip name starting with NN- or NN_,
// found while the MCU's listing streams in.
static std::string slotOf(int nn, std::initializer_list<const char*> pieces, bool finish = true) {
  SlotFinder f(nn);
  for (const char* p : pieces) f.feed(p, strlen(p));
  if (finish) f.finish();
  return f.found() ? std::string(f.name()) : std::string("<none>");
}

void test_slot_finds_dash_and_underscore() {
  TEST_ASSERT_EQUAL_STRING("03-Rings.bin", slotOf(3, {"DCIM recv file list\n01-Orient.bin\n02-SW130.bin\n03-Rings.bin\n04-Beeps.bin\n"}).c_str());
  TEST_ASSERT_EQUAL_STRING("07_Vader.bin", slotOf(7, {"06-A.bin\n07_Vader.bin\n"}).c_str());
  TEST_ASSERT_EQUAL_STRING("00-Zero.bin", slotOf(0, {"00-Zero.bin\n"}).c_str());
}

void test_slot_first_match_wins() {
  TEST_ASSERT_EQUAL_STRING("03-A.bin", slotOf(3, {"03-A.bin\n03_B.bin\n"}).c_str());
}

void test_slot_needs_exactly_two_digits() {
  TEST_ASSERT_EQUAL_STRING("<none>", slotOf(3, {"30-X.bin\n003-X.bin\n3-X.bin\n13-X.bin\n03X.bin\n"}).c_str());
  TEST_ASSERT_EQUAL_STRING("<none>", slotOf(5, {"01-A.bin\n02-B.bin\n"}).c_str());
}

void test_slot_split_reads_cr_and_last_line() {
  TEST_ASSERT_EQUAL_STRING("12-Split.bin", slotOf(12, {"11-A.bin\r\n1", "2-Sp", "lit.bin\r\n"}).c_str());
  TEST_ASSERT_EQUAL_STRING("12-Last.bin", slotOf(12, {"11-A.bin\n12-Last.bin"}).c_str());   // no LF: finish()
}

void test_slot_skips_names_unsafe_to_send() {
  TEST_ASSERT_EQUAL_STRING("<none>", slotOf(4, {"04-No ext\n04-Bad^x.bin\n"}).c_str());
  TEST_ASSERT_EQUAL_STRING("04-Ok.bin", slotOf(4, {"04-No ext\n04-Ok.bin\n"}).c_str());
  std::string longName = "04-" + std::string(70, 'x') + ".bin\n04-Short.bin\n";
  TEST_ASSERT_EQUAL_STRING("04-Short.bin", slotOf(4, {longName.c_str()}).c_str());
}

// 0.9.23: the found name's place among the listing's clip names (idx= in #HLFS).
void test_slot_position_counts_clip_names_only() {
  SlotFinder f(5);
  const char* l = "DCIM recv file list\nmculog:x\n01-A.bin\n02 bad.bin\n03-B.bin\n05-C.bin\n06-D.bin\n";
  f.feed(l, 9); f.feed(l + 9, strlen(l) - 9); f.finish();
  TEST_ASSERT_TRUE(f.found());
  TEST_ASSERT_EQUAL(3, f.position());                // 01-A, 03-B, 05-C
  SlotFinder g(9);
  g.feed(l, strlen(l)); g.finish();
  TEST_ASSERT_EQUAL(0, g.position());                // not found
  SlotFinder h("03-B.bin");
  h.feed(l, strlen(l)); h.finish();
  TEST_ASSERT_EQUAL(2, h.position());
  std::string longName = "04-" + std::string(70, 'x') + ".bin\n04-Short.bin\n";
  SlotFinder k(4);
  k.feed(longName.data(), longName.size()); k.finish();
  TEST_ASSERT_EQUAL(1, k.position());                // a line too long for a clip name is not counted
}

// A second read (#HLFT after a gap) starts again from the first name.
void test_slot_restart_forgets_the_first_read() {
  SlotFinder f(7);
  f.feed("01-A.bin\n02-B.bin\n", 18); f.finish();
  TEST_ASSERT_FALSE(f.found());
  f.restart();
  f.feed("01-A.bin\n02-B.bin\n07-C.bin\n", 27); f.finish();
  TEST_ASSERT_TRUE(f.found());
  TEST_ASSERT_EQUAL_STRING("07-C.bin", f.name());
  TEST_ASSERT_EQUAL(3, f.position());
}

// #HLFG<n> (0.9.23): the nth clip name of the streamed listing, no names kept.
static void feedAll(IndexFinder& f, const std::string& l, size_t piece) {
  for (size_t i = 0; i < l.size(); i += piece) f.feed(l.data() + i, std::min(piece, l.size() - i));
  f.finish();
}

void test_index_finder_takes_the_nth_clip_name() {
  const std::string l = "mculog:list\r\n\r\n02-Name.bin\r\nDCIM recv file list\r\n03-Name.bin\r\n04 x.bin\r\n05-Name.bin";
  IndexFinder f(3);
  feedAll(f, l, 5);
  TEST_ASSERT_TRUE(f.found());
  TEST_ASSERT_EQUAL_STRING("05-Name.bin", f.name());   // the last line, without a newline (finish)
  TEST_ASSERT_EQUAL(3, f.count());
  IndexFinder g(4);
  feedAll(g, l, 64);
  TEST_ASSERT_FALSE(g.found());
  TEST_ASSERT_EQUAL(3, g.count());
  TEST_ASSERT_EQUAL_STRING("", g.name());
}

// Past the old 32-name catalog, and past what fits 1 KB: up to the parser's 999.
void test_index_finder_reaches_any_n() {
  std::string l;
  for (int i = 0; i < 999; i++) {
    char n[40];
    snprintf(n, sizeof(n), "%02d-LongerClipName%03d.bin\n", i % 100, i);
    l += n;
  }
  TEST_ASSERT_TRUE(l.size() > 20000);
  IndexFinder f(999);
  feedAll(f, l, 128);
  TEST_ASSERT_TRUE(f.found());
  TEST_ASSERT_EQUAL_STRING("98-LongerClipName998.bin", f.name());
  TEST_ASSERT_EQUAL(999, f.count());
  IndexFinder g(33);
  feedAll(g, l, 7);
  TEST_ASSERT_EQUAL_STRING("32-LongerClipName032.bin", g.name());
}

// The catalog refresh (0.9.23): the count, the playing clip's position, and
// each name handed on in order (#HLFD's line).
static void collectName(void* ctx, const char* name) { static_cast<std::string*>(ctx)->append(name).append(","); }

void test_index_finder_counts_finds_position_and_hands_names_on() {
  std::string seen;
  IndexFinder f(0, "04-Name.bin", &collectName, &seen);
  feedAll(f, "02-Name.bin\nbad^.bin\n03-Name.bin\n04-Name.bin\n04-Name.bin.old\n05-Name.bin\n", 3);
  TEST_ASSERT_FALSE(f.found());                       // nth 0: no name taken
  TEST_ASSERT_EQUAL(4, f.count());
  TEST_ASSERT_EQUAL(3, f.position());
  TEST_ASSERT_EQUAL_STRING("02-Name.bin,03-Name.bin,04-Name.bin,05-Name.bin,", seen.c_str());
  IndexFinder g(0, "09-Gone.bin");
  feedAll(g, "02-Name.bin\n", 64);
  TEST_ASSERT_EQUAL(0, g.position());
  IndexFinder h(0, nullptr);
  feedAll(h, "", 64);
  TEST_ASSERT_EQUAL(0, h.count());
  TEST_ASSERT_EQUAL(0, h.position());
}

// A line longer than a clip name may be is skipped whole, never cut short.
void test_index_finder_skips_a_line_longer_than_a_clip_name() {
  std::string l = "04-" + std::string(70, 'x') + ".bin\n04-Short.bin\n";
  IndexFinder f(1);
  feedAll(f, l, 9);
  TEST_ASSERT_EQUAL_STRING("04-Short.bin", f.name());
  TEST_ASSERT_EQUAL(1, f.count());
  std::string exact = std::string(59, 'a') + ".bin\n";   // 63 characters: a clip name
  IndexFinder g(1);
  feedAll(g, exact, 10);
  TEST_ASSERT_EQUAL(63, (int)strlen(g.name()));
}

void test_index_finder_restart_counts_again() {
  IndexFinder f(3);
  feedAll(f, "01-A.bin\n02-B.bin\n", 64);
  TEST_ASSERT_FALSE(f.found());
  f.restart();
  feedAll(f, "01-A.bin\n02-B.bin\n03-C.bin\n", 64);
  TEST_ASSERT_TRUE(f.found());
  TEST_ASSERT_EQUAL_STRING("03-C.bin", f.name());
  TEST_ASSERT_EQUAL(3, f.count());
}

// Review 2026-12 (second): a read that began with the rest of an earlier
// listing (an "s" reply may pause longer than a read's quiet window) counts
// places from a clip further down. Each finder keeps the first clip name it
// read, so FanController can tell such a read from one that began at the
// listing's first clip. Lines that are no clip name (a header, a cut-off
// line, one too long) are passed over, as for counting.
void test_finders_keep_the_first_clip_name() {
  const std::string l = "DCIM recv file list\nin\n" + std::string(70, 'x') + ".bin\n02-A.bin\n03-B.bin\n";
  IndexFinder f(2);
  TEST_ASSERT_EQUAL_STRING("", f.first());
  feedAll(f, l, 7);
  TEST_ASSERT_EQUAL_STRING("02-A.bin", f.first());
  IndexFinder g(0);
  feedAll(g, "LongClipName.bin\n51-LongClipName.bin\n", 5);   // a read that began inside a line
  TEST_ASSERT_EQUAL_STRING("LongClipName.bin", g.first());
  g.restart();
  TEST_ASSERT_EQUAL_STRING("", g.first());
  feedAll(g, "00-First.bin\n", 64);
  TEST_ASSERT_EQUAL_STRING("00-First.bin", g.first());
  SlotFinder s(3);
  s.feed(l.data(), l.size());
  s.finish();
  TEST_ASSERT_TRUE(s.found());
  TEST_ASSERT_EQUAL_STRING("02-A.bin", s.first());
  SlotFinder t(2);                                   // found at once: it is the first clip name too
  t.feed(l.data(), l.size());
  TEST_ASSERT_EQUAL_STRING("02-A.bin", t.first());
  t.restart();
  TEST_ASSERT_EQUAL_STRING("", t.first());
  SlotFinder e("03-B.bin");
  e.feed(l.data(), l.size());
  e.finish();
  TEST_ASSERT_EQUAL_STRING("02-A.bin", e.first());
  SlotFinder none(9);
  none.feed("hello\n", 6);
  none.finish();
  TEST_ASSERT_EQUAL_STRING("", none.first());        // no clip name read: a card without clips
}

// A read may hold the end of one listing and then the next listing (the MCU
// printed the rest of a cut listing, then the one a later "s" asked for).
// The card's clip names are unique (one folder), so the first clip name read
// coming again is the next listing's start: the finders stop there, and do
// not count past the card's last clip into the next listing.
void test_finders_stop_where_the_next_listing_starts() {
  const std::string l = "01-A.bin\n02-B.bin\n03-C.bin\nDCIM recv file list\n01-A.bin\n02-B.bin\n05-E.bin\n";
  std::string seen;
  IndexFinder f(5, "02-B.bin", &collectName, &seen);
  feedAll(f, l, 4);
  TEST_ASSERT_FALSE(f.found());                      // the card has 3 clips
  TEST_ASSERT_EQUAL(3, f.count());
  TEST_ASSERT_EQUAL(2, f.position());
  TEST_ASSERT_EQUAL_STRING("01-A.bin,02-B.bin,03-C.bin,", seen.c_str());
  IndexFinder g(4);
  feedAll(g, l, 64);
  TEST_ASSERT_FALSE(g.found());
  g.restart();                                       // a restart forgets where the first listing started
  feedAll(g, "09-X.bin\n" + l, 64);
  TEST_ASSERT_TRUE(g.found());
  TEST_ASSERT_EQUAL_STRING("03-C.bin", g.name());
  SlotFinder s(5);
  s.feed(l.data(), l.size());
  s.finish();
  TEST_ASSERT_FALSE(s.found());
  SlotFinder e("05-E.bin");
  e.feed(l.data(), l.size());
  e.finish();
  TEST_ASSERT_FALSE(e.found());
  SlotFinder t(3);
  t.feed(l.data(), l.size());
  t.finish();
  TEST_ASSERT_EQUAL(3, t.position());
}

// Review 2026-12 (third): a read ends at a quiet window wherever that falls,
// so it may end inside a line. finish() still takes that last piece as a
// line, and endedMidLine() says it had no line end: a read that held no clip
// name then did not end before the first clip; it ended inside a line that
// may be the first clip's.
void test_finders_tell_a_read_that_ended_inside_a_line() {
  IndexFinder f(1);
  TEST_ASSERT_FALSE(f.endedMidLine());
  feedAll(f, "DCIM recv file list\n00-LongClipName.b", 6);
  TEST_ASSERT_TRUE(f.endedMidLine());
  TEST_ASSERT_EQUAL_STRING("", f.first());           // the piece is no clip name
  f.restart();
  TEST_ASSERT_FALSE(f.endedMidLine());
  feedAll(f, "DCIM recv file list\r\n", 6);
  TEST_ASSERT_FALSE(f.endedMidLine());               // ended at a line end, before the first clip
  IndexFinder g(1);
  feedAll(g, "DCIM recv file list\n" + std::string(70, 'x'), 64);
  TEST_ASSERT_TRUE(g.endedMidLine());                // a line too long for a clip name, cut
  IndexFinder h(1);
  feedAll(h, "01-A.bin\n02-B.bin", 64);
  TEST_ASSERT_TRUE(h.endedMidLine());                // the last line without one: taken, and told
  TEST_ASSERT_EQUAL(2, h.count());
  SlotFinder s(7);
  s.feed("DCIM recv file list\n00-Lo", 25);
  s.finish();
  TEST_ASSERT_TRUE(s.endedMidLine());
  TEST_ASSERT_EQUAL_STRING("", s.first());
  s.restart();
  TEST_ASSERT_FALSE(s.endedMidLine());
  s.feed("DCIM recv file list\n", 20);
  s.finish();
  TEST_ASSERT_FALSE(s.endedMidLine());
}

// 0.9.8 review: only a raw line that can change the MCU's settings or clip
// makes the UNPROMPTED guard forget its baseline; queries keep it.
// 0.9.8 restore: the same streamed listing scan, for one exact name.
void test_name_finder_matches_exactly() {
  SlotFinder f("04-Beeps.bin");
  const char* list = "01-Orient.bin\r\n04-Beeps.bin.old\n04-Beeps.bin\n05-SW078.bin\n";
  f.feed(list, 10);
  f.feed(list + 10, strlen(list) - 10);
  f.finish();
  TEST_ASSERT_TRUE(f.found());
  SlotFinder g("04-Beeps.bin");
  g.feed("04-Beeps.bi", 11);
  g.finish();
  TEST_ASSERT_FALSE(g.found());
  SlotFinder h("04-Beeps.bin");
  h.feed("04-Beeps.bin", 12);                       // last line without a newline
  h.finish();
  TEST_ASSERT_TRUE(h.found());
}

// 0.9.22 lists: one rule for a clip line's slot (#HLFT and #HLFH), and one
// streamed listing that finds the first name of every slot a list plays.
void test_clip_line_slot() {
  TEST_ASSERT_EQUAL(5, clipLineSlot("05-A.bin")); TEST_ASSERT_EQUAL(5, clipLineSlot("05_A.bin"));
  TEST_ASSERT_EQUAL(-1, clipLineSlot("5-A.bin")); TEST_ASSERT_EQUAL(-1, clipLineSlot("05A.bin"));
  TEST_ASSERT_EQUAL(-1, clipLineSlot("05-a b.bin")); TEST_ASSERT_EQUAL(-1, clipLineSlot("mculog:play file."));
}
void test_slot_names_first_in_listing_order_in_pieces() {
  const uint8_t slots[] = {21, 16}; char pool[512] = {0};
  SlotNames s(slots, 2, pool, sizeof(pool));
  const char* l = "mculog:x\n21-A.bin\n21_B.bin\n16-C.bin\n";
  s.feed(l, 7); s.feed(l + 7, strlen(l) - 7); s.finish();
  TEST_ASSERT_TRUE(s.found(21)); TEST_ASSERT_TRUE(s.found(16)); TEST_ASSERT_EQUAL(0, s.missing());
  TEST_ASSERT_EQUAL_STRING("21-A.bin", pool); TEST_ASSERT_EQUAL_STRING("16-C.bin", pool + 9);
}
void test_slot_names_second_read_adds_missing_only() {
  const uint8_t slots[] = {21, 16}; char pool[512] = {0};
  SlotNames s(slots, 2, pool, sizeof(pool));
  s.feed("21-A.bin\n", 9); s.finish();
  TEST_ASSERT_EQUAL(1, s.missing());
  s.feed("21-Z.bin\n16-C.bin", 17); s.finish();                      // last line without LF
  TEST_ASSERT_EQUAL(0, s.missing()); TEST_ASSERT_EQUAL_STRING("21-A.bin", pool);
  TEST_ASSERT_EQUAL_STRING("16-C.bin", pool + 9);
}
void test_slot_names_pool_exact_fit_and_overflow() {
  uint8_t slots[9]; std::string l; char pool[512];
  for (int i = 0; i < 9; i++) {
    slots[i] = (uint8_t)i;
    char n[64]; snprintf(n, sizeof(n), "%02d-%s.bin", i, std::string(56, 'a').c_str());   // 63 characters
    l += n; l += "\n";
  }
  pool[0] = 0; SlotNames eight(slots, 8, pool, sizeof(pool));
  eight.feed(l.data(), l.size()); eight.finish();
  TEST_ASSERT_FALSE(eight.full()); TEST_ASSERT_EQUAL(0, eight.missing());            // 8 x 64 = 512
  pool[0] = 0; SlotNames nine(slots, 9, pool, sizeof(pool));
  nine.feed(l.data(), l.size()); nine.finish();
  TEST_ASSERT_TRUE(nine.full());
}
// A line longer than a clip name may be is never kept cut short (the SlotFinder rule).
void test_slot_names_skip_a_line_longer_than_a_clip_name() {
  const uint8_t slots[] = {4}; char pool[512];
  SlotNames s(slots, 1, pool, sizeof(pool));
  std::string l = "04-" + std::string(70, 'x') + ".bin\n04-Short.bin\n";
  s.feed(l.data(), l.size()); s.finish();
  TEST_ASSERT_TRUE(s.found(4)); TEST_ASSERT_FALSE(s.found(5)); TEST_ASSERT_FALSE(s.full());
  TEST_ASSERT_EQUAL_STRING("04-Short.bin", pool);
  TEST_ASSERT_EQUAL(0, pool[13]);                                     // the pool ends at an empty string
}

void test_raw_line_may_change() {
  TEST_ASSERT_FALSE(rawLineMayChange("get_setting"));
  TEST_ASSERT_FALSE(rawLineMayChange("  get_playinfo"));
  TEST_ASSERT_FALSE(rawLineMayChange("s"));
  TEST_ASSERT_FALSE(rawLineMayChange("md5 03-Rings.bin"));
  TEST_ASSERT_TRUE(rawLineMayChange("m 1"));
  TEST_ASSERT_TRUE(rawLineMayChange("t 03-Rings.bin"));
  TEST_ASSERT_TRUE(rawLineMayChange("i"));
  TEST_ASSERT_TRUE(rawLineMayChange("d"));
  TEST_ASSERT_TRUE(rawLineMayChange("get_settingx"));     // not exactly a query: assume it changes
  TEST_ASSERT_TRUE(rawLineMayChange(""));
}


// 0.9.29: the card's names by slot, from a whole listing read, so #HLFT
// plays without reading the card again.
void test_slot_book_keeps_names_and_places_by_slot() {
  SlotBook b;
  TEST_ASSERT_FALSE(b.valid());
  b.begin();
  const char* names[] = {"00-SW098-white.bin", "notaclip", "07-x.bin", "63-Leia.bin", "07-y.bin"};
  for (const char* n : names) b.add(n);
  b.commit(true);
  TEST_ASSERT_TRUE(b.valid());
  const char* name = nullptr;
  int pos = 0;
  TEST_ASSERT_TRUE(b.find(63, &name, &pos));
  TEST_ASSERT_EQUAL_STRING("63-Leia.bin", name);
  TEST_ASSERT_EQUAL(4, pos);                     // place among all names added (the finders' count)
  TEST_ASSERT_TRUE(b.find(7, &name, &pos));       // the first name with that slot, as SlotFinder
  TEST_ASSERT_EQUAL_STRING("07-x.bin", name);
  TEST_ASSERT_EQUAL(3, pos);
  TEST_ASSERT_TRUE(b.find(0, &name, &pos));
  TEST_ASSERT_EQUAL(1, pos);
  TEST_ASSERT_FALSE(b.find(5, &name, &pos));      // not on the card
  TEST_ASSERT_FALSE(b.find(-1, &name, &pos));
  TEST_ASSERT_FALSE(b.find(100, &name, &pos));
}

void test_slot_book_knows_nothing_unless_a_whole_read_committed() {
  SlotBook b;
  const char* name = nullptr;
  int pos = 0;
  b.begin();
  b.add("03-a.bin");
  TEST_ASSERT_FALSE(b.find(3, &name, &pos));      // still filling
  b.commit(false);                                // a read that did not begin at the first clip
  TEST_ASSERT_FALSE(b.valid());
  TEST_ASSERT_FALSE(b.find(3, &name, &pos));
  b.begin();
  b.add("03-a.bin");
  b.commit(true);
  TEST_ASSERT_TRUE(b.find(3, &name, &pos));
  b.clear();                                      // the card changed
  TEST_ASSERT_FALSE(b.valid());
  TEST_ASSERT_FALSE(b.find(3, &name, &pos));
  b.begin();                                      // a new read forgets the old names
  b.add("04-b.bin");
  b.commit(true);
  TEST_ASSERT_FALSE(b.find(3, &name, &pos));
  TEST_ASSERT_TRUE(b.find(4, &name, &pos));
  TEST_ASSERT_EQUAL(1, pos);
}

void test_slot_book_leaves_out_a_name_with_no_room() {
  SlotBook b;
  b.begin();
  char n[40];
  for (int i = 0; i < 100; i++) {                 // 100 x 31 bytes: past the pool
    snprintf(n, sizeof(n), "%02d-aaaaaaaaaaaaaaaaaaaaaaaa.bin", i);
    b.add(n);
  }
  b.commit(true);
  const char* name = nullptr;
  int pos = 0;
  TEST_ASSERT_TRUE(b.find(0, &name, &pos));
  TEST_ASSERT_FALSE(b.find(99, &name, &pos));     // not kept: #HLFT reads the card for it
  TEST_ASSERT_TRUE(b.valid());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_raw_line_may_change);
  RUN_TEST(test_name_finder_matches_exactly);
  RUN_TEST(test_clip_line_slot);
  RUN_TEST(test_slot_names_first_in_listing_order_in_pieces);
  RUN_TEST(test_slot_names_second_read_adds_missing_only);
  RUN_TEST(test_slot_names_pool_exact_fit_and_overflow);
  RUN_TEST(test_slot_names_skip_a_line_longer_than_a_clip_name);
  RUN_TEST(test_slot_finds_dash_and_underscore);
  RUN_TEST(test_slot_first_match_wins);
  RUN_TEST(test_slot_needs_exactly_two_digits);
  RUN_TEST(test_slot_split_reads_cr_and_last_line);
  RUN_TEST(test_slot_skips_names_unsafe_to_send);
  RUN_TEST(test_slot_position_counts_clip_names_only);
  RUN_TEST(test_slot_restart_forgets_the_first_read);
  RUN_TEST(test_index_finder_takes_the_nth_clip_name);
  RUN_TEST(test_index_finder_reaches_any_n);
  RUN_TEST(test_index_finder_counts_finds_position_and_hands_names_on);
  RUN_TEST(test_index_finder_skips_a_line_longer_than_a_clip_name);
  RUN_TEST(test_index_finder_restart_counts_again);
  RUN_TEST(test_finders_keep_the_first_clip_name);
  RUN_TEST(test_finders_stop_where_the_next_listing_starts);
  RUN_TEST(test_finders_tell_a_read_that_ended_inside_a_line);
  RUN_TEST(test_mcu_log_keeps_mculog_lines);
  RUN_TEST(test_mcu_log_line_split_across_reads);
  RUN_TEST(test_mcu_log_drops_replies_and_noise);
  RUN_TEST(test_mcu_log_sanitized_and_cut);
  RUN_TEST(test_mcu_log_queue_keeps_oldest_and_counts_drops);
  RUN_TEST(test_raw_mesh_line_volume_levels);
  RUN_TEST(test_raw_mesh_line_other_commands);
  RUN_TEST(test_raw_line_longer_than_the_queue_is_refused);
  RUN_TEST(test_build_plain_and_with_args);
  RUN_TEST(test_build_command_with_digits);
  RUN_TEST(test_v_is_never_built);
  RUN_TEST(test_args_cannot_break_framing);
  RUN_TEST(test_bad_commands_refused);
  RUN_TEST(test_too_long_refused);
  RUN_TEST(test_clip_names);
  RUN_TEST(test_parse_setting);
  RUN_TEST(test_parse_setting_rejects_partial);
  RUN_TEST(test_parse_playinfo);
  RUN_TEST(test_parse_playinfo_quoted_name_with_space);
  RUN_TEST(test_parse_playinfo_empty_name);
  RUN_TEST(test_parse_playinfo_rejects_partial);
  RUN_TEST(test_parse_list);
  RUN_TEST(test_parse_list_has_no_cap);
  RUN_TEST(test_raw_mesh_allowlist);
  RUN_TEST(test_slot_book_keeps_names_and_places_by_slot);
  RUN_TEST(test_slot_book_knows_nothing_unless_a_whole_read_committed);
  RUN_TEST(test_slot_book_leaves_out_a_name_with_no_room);
  return UNITY_END();
}
