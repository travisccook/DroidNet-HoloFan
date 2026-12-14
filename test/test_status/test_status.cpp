#include <unity.h>
#include "command.h"
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

using namespace holofan;

void setUp() {}
void tearDown() {}

void test_ready_line() {
  Status s;
  s.state = FanState::READY; s.fileIndex = 3;
  strcpy(s.fileName, "04-Name.bin"); s.play = Play::PLAYING;
  s.progress = 47; s.total = 88; s.brightness = 3; s.volume = 2;
  s.loopAll = true; s.switcher = 1;
  char out[200];
  int n = formatStatus(s, out, sizeof(out));
  TEST_ASSERT_GREATER_THAN(0, n);
  TEST_ASSERT_EQUAL_STRING(
    "#HL:FAN st=READY idx=3 name=04-Name.bin play=ing prog=47 total=88 br=3 vol=2 loop=all sw=on err=none list=-",
    out);
}

void test_nomcu_defaults() {
  Status s;   // never heard from the MCU
  char out[200];
  formatStatus(s, out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING(
    "#HL:FAN st=NOMCU idx=0 name=- play=? prog=0 total=0 br=0 vol=0 loop=all sw=? err=none list=-", out);
}

void test_switcher_off_and_loop_one() {
  Status s;
  s.switcher = 0; s.loopAll = false; strcpy(s.err, "badindex");
  char out[200];
  formatStatus(s, out, sizeof(out));
  TEST_ASSERT_NOT_NULL(strstr(out, "loop=one sw=off err=badindex"));
}

// Longest possible status (24-char name, 10-digit numbers, longest err) fits one mesh command.
void test_status_worst_case_fits() {
  Status s;
  s.state = FanState::NOMCU; s.fileIndex = 2147483647;
  memset(s.fileName, 'x', 24); s.fileName[24] = '\0';
  s.play = Play::IDLE; s.progress = -2147483647 - 1; s.total = -2147483647 - 1;
  s.brightness = -2147483647 - 1; s.volume = -2147483647 - 1;
  memset(s.err, 'e', 15); s.err[15] = '\0';
  s.listPos = 30; s.listCount = 30;
  char out[300];
  int n = formatStatus(s, out, sizeof(out));
  TEST_ASSERT_GREATER_THAN(0, n);
  TEST_ASSERT_LESS_OR_EQUAL((int)REPLY_MAX, n);
}

void test_status_list_field() {
  Status s; char out[REPLY_MAX + 1];
  TEST_ASSERT_GREATER_THAN(0, formatStatus(s, out, sizeof(out)));
  TEST_ASSERT_NOT_NULL(strstr(out, " err=none list=-"));
  s.listPos = 3; s.listCount = 8;
  formatStatus(s, out, sizeof(out));
  TEST_ASSERT_NOT_NULL(strstr(out, " err=none list=3/8"));
  s.listPos = 0;
  formatStatus(s, out, sizeof(out));
  TEST_ASSERT_NOT_NULL(strstr(out, " list=-"));
}

void test_status_too_small_buffer() {
  Status s;
  char out[20];
  TEST_ASSERT_EQUAL(-1, formatStatus(s, out, sizeof(out)));
}

// #HLFD (0.9.23): the line is built as the listing streams in; n= counts
// every name, with no cap, and the names from 1 on follow while they fit.
static std::string lineOf(const std::vector<std::string>& names, size_t outSize = REPLY_MAX + 1) {
  CatalogLine c;
  for (const auto& n : names) c.add(n.c_str());
  std::vector<char> out(outSize + 1, 'X');
  int len = c.format(out.data(), outSize);
  TEST_ASSERT_EQUAL((int)names.size(), c.count());
  TEST_ASSERT_EQUAL((int)strlen(out.data()), len);
  return std::string(out.data());
}

// What #HLFD always meant: "#HL:FANDCIM n=<count>", then " k=<name>" from
// k = 1 on while the whole line fits `limit`; "" if the head does not.
static std::string reference(const std::vector<std::string>& names, size_t limit) {
  std::string out = "#HL:FANDCIM n=" + std::to_string(names.size());
  if (out.size() > limit) return "";
  for (size_t i = 0; i < names.size(); i++) {
    std::string item = " " + std::to_string(i + 1) + "=" + names[i];
    if (out.size() + item.size() > limit) break;
    out += item;
  }
  return out;
}

static std::vector<std::string> clipNames(int count, size_t len) {
  std::vector<std::string> v;
  for (int i = 0; i < count; i++) {
    char head[16];
    snprintf(head, sizeof(head), "%02d-%d", i % 100, i);
    std::string n = head;
    while (n.size() + 4 < len) n += 'x';
    v.push_back(n + ".bin");
  }
  return v;
}

void test_catalog_line() {
  TEST_ASSERT_EQUAL_STRING("#HL:FANDCIM n=2 1=02-Name.bin 2=03-Name.bin", lineOf({"02-Name.bin", "03-Name.bin"}).c_str());
}

void test_catalog_empty() {
  TEST_ASSERT_EQUAL_STRING("#HL:FANDCIM n=0", lineOf({}).c_str());
}

// Past the old 32-name catalog: n is the true count, the line one mesh command.
void test_catalog_line_counts_every_clip() {
  std::string l = lineOf(clipNames(40, 11));
  TEST_ASSERT_LESS_OR_EQUAL((int)REPLY_MAX, (int)l.size());
  TEST_ASSERT_EQUAL_STRING_LEN("#HL:FANDCIM n=40 1=00-0xxx.bin 2=01-1xxx.bin", l.c_str(), 44);
  TEST_ASSERT_NOT_NULL(strstr(strrchr(l.c_str(), ' '), "x.bin"));   // no half entry at the end
  TEST_ASSERT_EQUAL_STRING_LEN("#HL:FANDCIM n=1000 1=", lineOf(clipNames(1000, 12)).c_str(), 21);
}

// The same line as before for every count and name length, whatever the
// width of n= (9 to 10, 99 to 100, 999 to 1000 clips) or of the buffer.
void test_catalog_line_matches_the_old_rule() {
  const int counts[] = {0, 1, 2, 8, 9, 10, 11, 31, 32, 33, 40, 99, 100, 101, 999, 1000, 1001, 5000};
  const size_t lens[] = {5, 11, 12, 18, 19, 30, 63};
  for (int c : counts)
    for (size_t len : lens) {
      std::vector<std::string> names = clipNames(c, len);
      char what[48];
      snprintf(what, sizeof(what), "count %d, names of %u", c, (unsigned)len);
      TEST_ASSERT_EQUAL_STRING_MESSAGE(reference(names, REPLY_MAX).c_str(), lineOf(names).c_str(), what);
      TEST_ASSERT_EQUAL_STRING_MESSAGE(reference(names, 59).c_str(), lineOf(names, 60).c_str(), what);
      TEST_ASSERT_EQUAL_STRING_MESSAGE(reference(names, REPLY_MAX).c_str(), lineOf(names, 400).c_str(), what);
    }
}

// A head that does not fit gives an empty line, as before.
void test_catalog_line_head_too_long_for_the_buffer() {
  CatalogLine c;
  c.add("02-Name.bin");
  char out[10];
  TEST_ASSERT_EQUAL(0, c.format(out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("", out);
  TEST_ASSERT_EQUAL(0, c.format(out, 0));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_ready_line);
  RUN_TEST(test_nomcu_defaults);
  RUN_TEST(test_switcher_off_and_loop_one);
  RUN_TEST(test_status_worst_case_fits);
  RUN_TEST(test_status_list_field);
  RUN_TEST(test_status_too_small_buffer);
  RUN_TEST(test_catalog_line);
  RUN_TEST(test_catalog_empty);
  RUN_TEST(test_catalog_line_counts_every_clip);
  RUN_TEST(test_catalog_line_matches_the_old_rule);
  RUN_TEST(test_catalog_line_head_too_long_for_the_buffer);
  return UNITY_END();
}
