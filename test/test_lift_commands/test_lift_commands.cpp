#include <unity.h>
#include <stdio.h>
#include <string.h>
#include "LiftCommands.h"

using namespace lift;

void setUp() {}
void tearDown() {}

static void expect(const char* line, Cmd c, int32_t v = 0) {
  LiftCmd out;
  TEST_ASSERT_TRUE_MESSAGE(parseLift(line, out), line);
  TEST_ASSERT_EQUAL_MESSAGE((int)c, (int)out.cmd, line);
  TEST_ASSERT_EQUAL_MESSAGE(v, out.value, line);
}
static void reject(const char* line) {
  LiftCmd out;
  TEST_ASSERT_FALSE_MESSAGE(parseLift(line, out), line);
}

void test_motion_commands() {
  expect("#HLU", Cmd::UP); expect("#HLD", Cmd::DOWN); expect("#HLS", Cmd::STOP);
  expect("#HLH", Cmd::HOME); expect("#HLX", Cmd::CLEAR);
  expect("#HLG5000", Cmd::GOTO, 5000); expect("#HLG0", Cmd::GOTO, 0); expect("#HLG-120", Cmd::GOTO, -120);
}

void test_config_commands() {
  expect("#HLV128", Cmd::SPEED, 128); expect("#HLV0", Cmd::SPEED, 0); expect("#HLV255", Cmd::SPEED, 255);
  expect("#HLM20", Cmd::MARGIN, 20);
  expect("#HLON", Cmd::MOTOR_ON); expect("#HLOF", Cmd::MOTOR_OFF);
  expect("#HLSAVE", Cmd::SAVE); expect("#HLLOAD", Cmd::LOAD); expect("#HLCFGRST", Cmd::CFG_RESET);
  expect("#HLR", Cmd::REBOOT);
  expect("#HLF1", Cmd::FAN_ON); expect("#HLF0", Cmd::FAN_OFF);
}

void test_queries() {
  expect("#HLQ", Cmd::Q_STATUS); expect("#HLP", Cmd::Q_POS); expect("#HLL", Cmd::Q_LIMITS);
  expect("#HLE", Cmd::Q_ENC); expect("#HLI", Cmd::Q_INFO); expect("#HL?", Cmd::Q_HELP);
  TEST_ASSERT_TRUE(isQuery(Cmd::Q_STATUS));
  TEST_ASSERT_FALSE(isQuery(Cmd::UP));
}

// #HLSAVE must not be read as #HLS (stop) plus junk, and so on.
void test_longest_words_win() {
  expect("#HLSAVE", Cmd::SAVE);
  expect("#HLS", Cmd::STOP);
  reject("#HLSA");
  reject("#HLSTOP");
}

void test_rejects_bad_input() {
  reject(""); reject("#HL"); reject("#hlu"); reject("HLU"); reject("#HLU1"); reject("#HLUX");
  reject("#HLG"); reject("#HLG12a"); reject("#HLG1.5"); reject("#HLG-"); reject("#HLG99999999999");
  reject("#HLV256"); reject("#HLV-1"); reject("#HLV"); reject("#HLM-5");
  reject("#HLC");                                   // documented calibrate: not implemented
  reject("#HLFG1"); reject("#HLFP"); reject("#HLF2"); // playback is the fan's
  reject("#HLZQ");                                  // node family, parsed elsewhere
}

void test_normalize_strips_soh_and_terminators() {
  char a[] = "\x01#HLU\r";
  TEST_ASSERT_EQUAL_STRING("#HLU", normalizeLine(a));
  char b[] = "#HLG100\r\n";
  TEST_ASSERT_EQUAL_STRING("#HLG100", normalizeLine(b));
  char c[] = "";
  TEST_ASSERT_EQUAL_STRING("", normalizeLine(c));
}

void test_is_motion_start() {
  TEST_ASSERT_TRUE(isMotionStart(Cmd::UP));
  TEST_ASSERT_TRUE(isMotionStart(Cmd::DOWN));
  TEST_ASSERT_TRUE(isMotionStart(Cmd::HOME));
  TEST_ASSERT_TRUE(isMotionStart(Cmd::GOTO));
  TEST_ASSERT_FALSE(isMotionStart(Cmd::STOP));
  TEST_ASSERT_FALSE(isMotionStart(Cmd::CLEAR));
  TEST_ASSERT_FALSE(isMotionStart(Cmd::SPEED));
  TEST_ASSERT_FALSE(isMotionStart(Cmd::Q_STATUS));
  TEST_ASSERT_FALSE(isMotionStart(Cmd::FAN_ON));
  TEST_ASSERT_FALSE(isMotionStart(Cmd::MOTOR_ON));
}

void test_is_stop_line() {
  TEST_ASSERT_TRUE(isStopLine("#HLS"));
  TEST_ASSERT_TRUE(isStopLine("#HLS\r"));
  TEST_ASSERT_TRUE(isStopLine("\x01#HLS\r\n"));
  TEST_ASSERT_FALSE(isStopLine("#HLSAVE"));
  TEST_ASSERT_FALSE(isStopLine("#HLU"));
  TEST_ASSERT_FALSE(isStopLine("#HL"));
}

static Status sample() {
  Status s;
  s.state = State::MOVING; s.pos = 4520; s.target = 5000; s.homed = true; s.speed = 128;
  s.upper = false; s.lower = true; s.fan = true; s.enc = 4521; s.fw = "2.0.0"; s.slot = "app0";
  return s;
}

void test_status_reply() {
  char out[200];
  int n = formatReply(Cmd::Q_STATUS, sample(), out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING("#HL:STATUS state=MOVING pos=4520 target=5000 homed=1 speed=128 limits=0,1 fan=1", out);
  TEST_ASSERT_EQUAL((int)strlen(out), n);
}

void test_status_reply_with_error_is_one_token() {
  Status s = sample();
  s.state = State::ERROR;
  s.error = "Stall detected, motor^stopped";
  char out[200];
  formatReply(Cmd::Q_STATUS, s, out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING("#HL:STATUS state=ERROR pos=4520 target=5000 homed=1 speed=128 limits=0,1 fan=1 error=Stall_detected_motorstopped", out);
}

void test_value_replies() {
  char out[200];
  formatReply(Cmd::Q_POS, sample(), out, sizeof(out));    TEST_ASSERT_EQUAL_STRING("#HL:POS 4520", out);
  formatReply(Cmd::Q_LIMITS, sample(), out, sizeof(out)); TEST_ASSERT_EQUAL_STRING("#HL:LIMITS upper=0 lower=1", out);
  formatReply(Cmd::Q_ENC, sample(), out, sizeof(out));    TEST_ASSERT_EQUAL_STRING("#HL:ENC 4521", out);
  formatReply(Cmd::Q_INFO, sample(), out, sizeof(out));   TEST_ASSERT_EQUAL_STRING("#HL:INFO ver=2.0.0 board=ESP32ThingPlus slot=app0 guard=0 hw=0 perm=0", out);
  TEST_ASSERT_TRUE(formatReply(Cmd::Q_HELP, sample(), out, sizeof(out)) > 0);
}

// Replies travel as ";S<port>,<reply>" inside one 187-char WCB command.
void test_every_reply_fits_one_mesh_command() {
  Status s = sample();
  s.state = State::ERROR;
  s.pos = -10000000; s.target = -10000000; s.enc = -9999999999LL;
  s.error = "an extremely long error message that goes on and on and on and on and on and on";
  s.fw = "10.20.30-rc1"; s.slot = "app1";
  s.guard = 20; s.hw = s.perm = 4294967295u;
  const Cmd qs[] = {Cmd::Q_STATUS, Cmd::Q_POS, Cmd::Q_LIMITS, Cmd::Q_ENC, Cmd::Q_INFO, Cmd::Q_HELP};
  for (Cmd q : qs) {
    char out[200];
    int n = formatReply(q, s, out, sizeof(out));
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_TRUE_MESSAGE(n + 4 <= 187, out);    // ";S5," prefix
    TEST_ASSERT_NULL(strchr(out, '^'));
    TEST_ASSERT_NOT_EQUAL('{', out[0]);
  }
}

void test_non_query_and_small_buffer_fail() {
  char out[8];
  TEST_ASSERT_EQUAL(-1, formatReply(Cmd::UP, sample(), out, sizeof(out)));
  TEST_ASSERT_EQUAL(-1, formatReply(Cmd::Q_STATUS, sample(), out, sizeof(out)));
}

// ---- #HLQD<var>[,<c>]: "is the lift down?", answered into a WCB variable ----

static DownQuery expectDown(const char* line, const char* var, char c) {
  DownQuery q;
  TEST_ASSERT_TRUE_MESSAGE(parseDownQuery(line, q), line);
  TEST_ASSERT_EQUAL_STRING_MESSAGE(var, q.var, line);
  TEST_ASSERT_EQUAL_MESSAGE(c, q.cmdChar, line);
  return q;
}
static void rejectDown(const char* line) {
  DownQuery q;
  TEST_ASSERT_FALSE_MESSAGE(parseDownQuery(line, q), line);
}

void test_down_query_parses_variable_with_default_char() {
  expectDown("#HLQDliftdown", "liftdown", ';');
  expectDown("#HLQDx", "x", ';');
  expectDown("#HLQD_", "_", ';');
  expectDown("#HLQDLift_Down_2", "Lift_Down_2", ';');           // case kept: WCB names are case-sensitive
  expectDown("#HLQD123456789012345", "123456789012345", ';');   // 15, the WCB's longest name
}

void test_down_query_custom_command_char() {
  expectDown("#HLQDliftdown,:", "liftdown", ':');
  expectDown("#HLQDliftdown,;", "liftdown", ';');
  const char ok[] = "!\"#$%&'()*+-./:;<=>?@[\\]_`|}~";   // printable, not alphanumeric, not ^ , { or space
  for (const char* p = ok; *p; p++) {
    char line[32];
    snprintf(line, sizeof(line), "#HLQDv,%c", *p);
    expectDown(line, "v", *p);
  }
}

void test_down_query_rejects_bad_variable() {
  rejectDown("#HLQD");                        // no name
  rejectDown("#HLQD,;");                      // no name, with a character
  rejectDown("#HLQD1234567890123456");        // 16 characters
  rejectDown("#HLQDlift-down");
  rejectDown("#HLQDlift.down");
  rejectDown("#HLQDlift down");
  rejectDown("#HLQDlift^down");
  rejectDown("#HLQDlift{");
  rejectDown("#HLQDlift;down");
  rejectDown("#HLQDlift\t");
  rejectDown("#HLQDlift\xC3\xA9");            // not ASCII
}

void test_down_query_rejects_bad_command_char() {
  rejectDown("#HLQDliftdown,");               // a comma and nothing after it
  rejectDown("#HLQDliftdown,::");             // more than one character
  rejectDown("#HLQDliftdown,;,;");
  rejectDown("#HLQDliftdown,a");              // alphanumeric
  rejectDown("#HLQDliftdown,Z");
  rejectDown("#HLQDliftdown,5");
  rejectDown("#HLQDliftdown,^");              // the WCB's delimiter
  rejectDown("#HLQDliftdown,,");              // the WCB's separator
  rejectDown("#HLQDliftdown, ");              // space
  rejectDown("#HLQDliftdown,{");              // a WCB reads a line starting with { as JSON
  rejectDown("#HLQDliftdown,\t");
  rejectDown("#HLQDliftdown,\x7f");
  rejectDown("#HLQDliftdown,\xC3");
}

void test_down_query_prefix_and_the_other_queries() {
  rejectDown("");
  rejectDown("#HLQ");
  rejectDown("#hlqdliftdown");
  rejectDown("HLQDliftdown");
  rejectDown("#HLQliftdown");
  LiftCmd lc;
  TEST_ASSERT_FALSE(parseLift("#HLQDliftdown", lc));   // not read as another lift command
  expect("#HLQ", Cmd::Q_STATUS);                         // #HLQ is unchanged
}

// d = 1 only when the lower switch is pressed and the motor is not driven
// (and the upper switch is not pressed: below).
void test_lift_is_down_only_on_the_switch_and_still() {
  Status s;
  s.lower = true;
  const State still[] = {State::IDLE, State::STOPPED, State::ERROR, State::MOVING_DOWN};
  const State driven[] = {State::HOMING, State::MOVING, State::MOVING_UP};
  for (State st : still) { s.state = st; TEST_ASSERT_TRUE(isLiftDown(s)); }
  for (State st : driven) { s.state = st; TEST_ASSERT_FALSE(isLiftDown(s)); }
  s.lower = false;
  for (State st : still) { s.state = st; TEST_ASSERT_FALSE(isLiftDown(s)); }
  for (State st : driven) { s.state = st; TEST_ASSERT_FALSE(isLiftDown(s)); }
}

// Not homed, an error or a stop do not matter on their own: the switch decides.
void test_lift_is_down_follows_the_switch_not_homing_or_errors() {
  Status s;
  s.lower = true; s.homed = false; s.state = State::IDLE;
  TEST_ASSERT_TRUE(isLiftDown(s));
  s.state = State::ERROR; s.error = "Motor stalled";
  TEST_ASSERT_TRUE(isLiftDown(s));
  s.lower = false; s.upper = true; s.homed = true; s.state = State::IDLE;   // up
  TEST_ASSERT_FALSE(isLiftDown(s));
  s.upper = false; s.state = State::STOPPED;                                // stopped short of the switch
  TEST_ASSERT_FALSE(isLiftDown(s));
}

// The switches are normally closed: a broken wire or a lost common GND reads
// "pressed". Both switches pressed at once is the reading the HoloLifter's
// checkWiring() calls a wiring fault: never 1, in any state.
void test_lift_is_not_down_when_both_switches_read_pressed() {
  Status s;
  s.lower = true; s.upper = true;
  const State all[] = {State::IDLE, State::HOMING, State::MOVING, State::MOVING_UP,
                       State::MOVING_DOWN, State::STOPPED, State::ERROR};
  for (State st : all) { s.state = st; TEST_ASSERT_FALSE(isLiftDown(s)); }
  s.upper = false; s.state = State::IDLE;
  TEST_ASSERT_TRUE(isLiftDown(s));
}

void test_lowering_onto_the_switch_counts_as_down() {            // 5.6, fix 1
  Status s; s.state = State::MOVING_DOWN;
  s.lower = true;                 TEST_ASSERT_TRUE(isLiftDown(s));
  s.upper = true;                 TEST_ASSERT_FALSE(isLiftDown(s));   // both pressed: wiring fault
  s.upper = false; s.lower = false; TEST_ASSERT_FALSE(isLiftDown(s));
  s.state = State::HOMING; s.lower = true; TEST_ASSERT_FALSE(isLiftDown(s));
}

void test_down_answer_text() {
  char out[40];
  DownQuery q = expectDown("#HLQDliftdown", "liftdown", ';');
  int n = formatDownAnswer(q, true, out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING(";V,liftdown,1", out);
  TEST_ASSERT_EQUAL((int)strlen(out), n);
  TEST_ASSERT_EQUAL(13, formatDownAnswer(q, false, out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING(";V,liftdown,0", out);
  q = expectDown("#HLQDliftdown,:", "liftdown", ':');
  formatDownAnswer(q, true, out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING(":V,liftdown,1", out);
  q = expectDown("#HLQDLift_Down_2,#", "Lift_Down_2", '#');
  formatDownAnswer(q, false, out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING("#V,Lift_Down_2,0", out);
}

void test_down_answer_refuses_a_bad_query_or_small_buffer() {
  char out[40];
  DownQuery q;
  strcpy(q.var, "liftdown");
  q.cmdChar = '{'; TEST_ASSERT_EQUAL(-1, formatDownAnswer(q, true, out, sizeof(out)));
  q.cmdChar = '^'; TEST_ASSERT_EQUAL(-1, formatDownAnswer(q, true, out, sizeof(out)));
  q.cmdChar = 'a'; TEST_ASSERT_EQUAL(-1, formatDownAnswer(q, true, out, sizeof(out)));
  q.cmdChar = ';';
  strcpy(q.var, "");    TEST_ASSERT_EQUAL(-1, formatDownAnswer(q, true, out, sizeof(out)));
  strcpy(q.var, "a^b"); TEST_ASSERT_EQUAL(-1, formatDownAnswer(q, true, out, sizeof(out)));
  strcpy(q.var, "liftdown");
  char small[13];       // ";V,liftdown,1" needs 14 with its NUL
  TEST_ASSERT_EQUAL(-1, formatDownAnswer(q, true, small, sizeof(small)));
  char exact[14];
  TEST_ASSERT_EQUAL(13, formatDownAnswer(q, true, exact, sizeof(exact)));
  TEST_ASSERT_EQUAL_STRING(";V,liftdown,1", exact);
}

// Whatever the parser accepts gives an answer a WCB runs as a command: it
// never starts with { (JSON to a WCB), never holds ^ (the WCB's delimiter)
// and fits one mesh command.
void test_every_accepted_down_query_answers_safely() {
  int accepted = 0;
  for (int c = 1; c < 256; c++) {
    char line[40];
    snprintf(line, sizeof(line), "#HLQD123456789012345,%c", (char)c);
    DownQuery q;
    if (!parseDownQuery(line, q)) continue;
    accepted++;
    for (int d = 0; d < 2; d++) {
      char out[40];
      int n = formatDownAnswer(q, d == 1, out, sizeof(out));
      TEST_ASSERT_TRUE_MESSAGE(n > 0, line);
      TEST_ASSERT_TRUE(n <= 187);
      TEST_ASSERT_NOT_EQUAL('{', out[0]);
      TEST_ASSERT_NULL(strchr(out, '^'));
    }
  }
  TEST_ASSERT_EQUAL(29, accepted);   // 32 printable non-alphanumerics, less ^ , and {
}

void test_info_reports_the_guard() {                              // 5.7: about 88 characters
  Status s = sample(); s.fw = "1.1.0"; s.slot = "app0";
  s.guard = 20; s.hw = 4294967295u; s.perm = 4294967295u;
  char out[200];
  TEST_ASSERT_EQUAL(88, formatReply(Cmd::Q_INFO, s, out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING(
    "#HL:INFO ver=1.1.0 board=ESP32ThingPlus slot=app0 guard=20 hw=4294967295 perm=4294967295", out);
}

void test_help_lists_the_guard_lines() {                          // 5.7: about 146 characters
  char out[200];
  TEST_ASSERT_EQUAL(146, formatReply(Cmd::Q_HELP, sample(), out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("#HL:HELP U D S H X G<pos> V<0-255> M<n> ON OF SAVE LOAD CFGRST R Q P L E I ? F1 F0 "
                           "QD<var>[,<c>] A<n>,<s>,<var> AG<node> F1,<n> Z<P|I|N|KS|KP|X|Q>", out);
}

void test_help_lists_the_down_query() {
  char out[200];
  TEST_ASSERT_TRUE(formatReply(Cmd::Q_HELP, sample(), out, sizeof(out)) > 0);
  TEST_ASSERT_NOT_NULL(strstr(out, " QD<var>[,<c>] "));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_motion_commands);
  RUN_TEST(test_config_commands);
  RUN_TEST(test_queries);
  RUN_TEST(test_longest_words_win);
  RUN_TEST(test_rejects_bad_input);
  RUN_TEST(test_normalize_strips_soh_and_terminators);
  RUN_TEST(test_is_stop_line);
  RUN_TEST(test_is_motion_start);
  RUN_TEST(test_status_reply);
  RUN_TEST(test_status_reply_with_error_is_one_token);
  RUN_TEST(test_value_replies);
  RUN_TEST(test_every_reply_fits_one_mesh_command);
  RUN_TEST(test_non_query_and_small_buffer_fail);
  RUN_TEST(test_down_query_parses_variable_with_default_char);
  RUN_TEST(test_down_query_custom_command_char);
  RUN_TEST(test_down_query_rejects_bad_variable);
  RUN_TEST(test_down_query_rejects_bad_command_char);
  RUN_TEST(test_down_query_prefix_and_the_other_queries);
  RUN_TEST(test_lift_is_down_only_on_the_switch_and_still);
  RUN_TEST(test_lift_is_down_follows_the_switch_not_homing_or_errors);
  RUN_TEST(test_lift_is_not_down_when_both_switches_read_pressed);
  RUN_TEST(test_down_answer_text);
  RUN_TEST(test_down_answer_refuses_a_bad_query_or_small_buffer);
  RUN_TEST(test_every_accepted_down_query_answers_safely);
  RUN_TEST(test_help_lists_the_down_query);
  RUN_TEST(test_lowering_onto_the_switch_counts_as_down);
  RUN_TEST(test_info_reports_the_guard);
  RUN_TEST(test_help_lists_the_guard_lines);
  return UNITY_END();
}
