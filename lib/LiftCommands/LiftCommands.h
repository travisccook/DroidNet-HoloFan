// #HL lift-command parser and query-reply formatter (docs/SERIAL_COMMANDS.md).
// Pure C++: no Arduino headers, tested in the native env.
// Executing a command (MotionController calls) happens in src/HoloMesh.cpp.
#ifndef LIFT_COMMANDS_H
#define LIFT_COMMANDS_H
#include <stddef.h>
#include <stdint.h>

namespace lift {

enum class Cmd {
  NONE,
  UP, DOWN, STOP, HOME, GOTO, CLEAR,              // motion (CLEAR = #HLX)
  SPEED, MARGIN, MOTOR_ON, MOTOR_OFF,              // config
  SAVE, LOAD, CFG_RESET, REBOOT,
  FAN_ON, FAN_OFF,                                 // relay (#HLF1 / #HLF0)
  Q_STATUS, Q_POS, Q_LIMITS, Q_ENC, Q_INFO, Q_HELP // queries (reply)
};

struct LiftCmd {
  Cmd     cmd = Cmd::NONE;
  int32_t value = 0;      // GOTO position, SPEED 0-255, MARGIN >= 0
};

// Strip a leading SOH (0x01, WCB Wizard marker) and trailing CR/LF/space in
// place; returns the start of the cleaned line.
char* normalizeLine(char* line);

// Parse one normalized line. False if it is not a lift command (including
// every #HLF playback command and the #HLZ family, handled elsewhere).
bool parseLift(const char* line, LiftCmd& out);

bool isQuery(Cmd c);

// True for the commands that start motion (UP, DOWN, HOME, GOTO); false for STOP and all others.
bool isMotionStart(Cmd c);

// True if a raw (not yet normalized) line is exactly the stop command #HLS.
// Safe to call on the radio task: no writes, bounded reads.
bool isStopLine(const char* raw);

enum class State { IDLE, HOMING, MOVING, MOVING_UP, MOVING_DOWN, STOPPED, ERROR };

struct Status {
  State   state = State::IDLE;
  int32_t pos = 0;
  int32_t target = 0;
  bool    homed = false;
  uint8_t speed = 0;
  bool    upper = false;      // limit triggered
  bool    lower = false;
  bool    fan = false;        // relay on
  int64_t enc = 0;            // raw encoder count
  const char* error = "";     // MotionController error message
  const char* fw = "";
  const char* slot = "";      // running OTA slot label, e.g. "app0"
  uint8_t  guard = 0;         // lift guard node (0 = off)
  uint32_t hw = 0;            // highest permission number ever seen
  uint32_t perm = 0;          // the live permission's number, 0 when none
};

// Format the reply for a query command into out (no trailing CR; the WCB adds
// it). Returns the length, or -1 if `cmd` is not a query or out is too small.
int formatReply(Cmd cmd, const Status& s, char* out, size_t outSize);

// ---- #HLQD<var>[,<c>]: "is the lift down?", answered into a WCB variable ----
// The answer "<c>V,<var>,<d>" is a WCB command: sent to the asking WCB, it
// sets that WCB's variable <var> to d, which its stored commands can test
// with IF. Who gets the answer is decided in src/HoloMesh.cpp.

static constexpr size_t WCB_VAR_MAX = 15;   // the WCB's longest variable name

struct DownQuery {
  char var[WCB_VAR_MAX + 1] = {0};   // 1-15 of A-Z a-z 0-9 _
  char cmdChar = ';';                // the asking WCB's command character
};

// A WCB variable name: 1-15 ASCII letters, digits or underscores.
bool isWcbVarName(const char* s);

// A command character the answer may start with: printable ASCII, not a
// letter or digit, and not ^ (WCB delimiter), comma (WCB separator), {
// (a WCB reads such a line as JSON) or space.
bool isWcbCmdChar(char c);

// Parse one normalized line "#HLQD<var>" or "#HLQD<var>,<c>". False for
// anything else, including a bad name or character (no answer is sent).
bool parseDownQuery(const char* line, DownQuery& out);

// True only when the lower limit switch reads pressed, the upper one does
// not (both pressed is a wiring fault), and the motor is not being driven
// (not HOMING, MOVING or MOVING_UP). MOVING_DOWN counts like the still
// states: a lift lowering onto its switch is down, and handleManualDown stops
// the motor on the switch on its next update anyway. Homing, STOPPED and ERROR
// do not matter on their own: the switch decides, so a lift that stops
// short of it answers 0. A broken lower-switch wire reads pressed, so it
// answers 1 wherever the lift is.
bool isLiftDown(const Status& s);

// Format the answer "<c>V,<var>,<1|0>" into out (no trailing CR). Returns
// the length, or -1 if the query is not valid or out is too small.
int formatDownAnswer(const DownQuery& q, bool down, char* out, size_t outSize);

}  // namespace lift
#endif
