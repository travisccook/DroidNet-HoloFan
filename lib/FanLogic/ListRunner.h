// The clip list's runner (HoloFan 0.9.22). It runs on the MCU task and
// drives McuLink and FanController for the one list in the mailbox.
//
// A start: take(gen, busy) with the generation a LIST_START carried. An
// older generation does nothing (a newer list, or an end, came since); busy
// (a #HLFY/#HLFE/#HLFJ test, maintenance) refuses it at once. Otherwise the
// runner takes the request into the record and, at the next tick, captures
// the clip names: when the fan is READY, or as soon as it gets READY within
// LIST_READY_WAIT_MS of the mesh task accepting the start (else refused
// why=nomcu). The capture is one streamed "s" listing over the list's
// distinct slots into the record's name pool, and one more with
// LIST_QUIET_MS as its quiet when a slot is still missing: no answer to the
// first read refuses it (timeout), a pool too small too (names), no slot
// found too (noslot). Then started, entry 1's change, and once that change
// has settled "i" (loop one), once per start, if the list is still live.
//
// Each change (C2§8.3): the "t" with a drain, then "play file" within
// LIST_CONFIRM_MS, or LIST_CONFIRM_LATE_MS more (try=1); an MCU that sent no
// byte at all since gets the same "t" once more, with no drain (try=2); one
// that is still unseen gets the settle and one PlayInfo read (conf=playinfo
// when it names the entry's clip). Then the report (about 3.9 s after the
// first "t" at most: the sum of its wait budgets, 3.83 s, plus small
// overruns, C2§5.4) and the settle, which can delay the next change
// (late=). A confirmed change makes the next due its first send plus the
// entry's play time; a missed one leaves the clip before playing and makes
// the next due LIST_FAIL_GAP_MS after PlayInfo answered (or timed out);
// LIST_FAIL_MAX misses in a row end the list (failed). A change already due
// when the runner is free goes at once.
//
// The hush (FL§5.8): before a change, an MCU exchange starts only when its
// room fits before the change is due (mayStart); the heartbeat also right
// after a change (beatMay); the poll's parts by their rooms, each asked as it
// is about to start (pollGate; the settings read takes the long room while a
// clip lease's restore is pending, and the Bluetooth switch waits until no
// list is left). Inside the hush only the change itself and one doubt read
// run.
//
// What ends a running list from here (FL§5.9): two PlayInfo readings in a
// row, each asked LIST_READ_AFTER_MS or more after the last list "t", that
// name another clip than the entry playing, or say not playing (taken). The
// first is a doubt: read again at once when PlayInfo's room fits, else once
// inside the hush until LIST_DOUBT_LAST_MS before the change, with no settle;
// anything but an agreeing answer is taken, and so is a doubt with no read
// left before the change: no "t" goes out on a doubt. Loop all at a settings
// read after the list's own "i" (taken). The fan going NOMCU (nomcu).
//
// At boot (FL§5.12, §5.13), with a list record from before the reset (the
// mailbox STARTING, taken): one PlayInfo read and listBootFor's decision. A
// power-on decides at once (mcu=- when the fan is NOMCU) and always ends the
// list, why=power. Any other reset reads when the fan is READY, waiting in
// tick() up to LIST_READY_WAIT_MS after boot() (else why=reset), and resumes
// the entry the MCU plays (the current one, or the next when a change went
// just before the reset), timed from PlayInfo's progress, with no "i"; any
// other clip ends it, why=reset. A command that ends the list first wins.
//
// The mailbox's generation is checked before every list "t". Every member
// starts at zero, so a static runner lands in .bss; attach() sets the
// pointers and the clock at run time.
#ifndef FANLOGIC_LIST_RUNNER_H
#define FANLOGIC_LIST_RUNNER_H
#include <stdint.h>
#include <type_traits>
#include "ClipList.h"
#include "FanController.h"
#include "ListMailbox.h"
#include "command.h"

namespace fanlogic {

// The MCU exchanges a list may let start before its next change, by the
// room each needs (ListRunner::mayStart).
enum class ListWork : uint8_t { BEAT, ACTION, PLAYINFO, SETTINGS, RAW, LONG };
constexpr uint32_t LIST_CONFIRM_MS = 250, LIST_CONFIRM_LATE_MS = 30, LIST_FAIL_GAP_MS = 1000;
constexpr int      LIST_FAIL_MAX = 3;
constexpr uint32_t LIST_READY_WAIT_MS = 10000;
constexpr uint32_t LIST_ROOM_BEAT_MS = 300, LIST_ROOM_ACTION_MS = 800, LIST_ROOM_PLAYINFO_MS = 1500,
                   LIST_ROOM_SETTINGS_MS = 1600, LIST_ROOM_RAW_MS = 2400, LIST_ROOM_LONG_MS = 4500;
constexpr uint32_t LIST_DOUBT_LAST_MS = 500, LIST_READ_AFTER_MS = 1000;

uint32_t listRoomMs(ListWork w);
// A raw MCU line ("<cmd> [args]", leading spaces skipped): get_setting and
// get_playinfo are RAW; s and md5 LONG; anything else ACTION.
ListWork listWorkForRaw(const char* line);
// A command the fan queued itself: BLUETOOTH, CATALOG_REFRESH, PLAY_SLOT and
// (0.9.23: it reads the listing too) PLAY_INDEX are LONG; anything else ACTION.
ListWork listWorkForCmd(const holofan::Cmd& c);
// The [mcu] mirror: a "play file" line while own > 0 is one a list "t"
// produced: own - 1, and true (drop it). Otherwise false, own unchanged.
bool dropOwnPlayLine(const char* line, int& own);

class ListRunner {                                    // every member starts at zero
 public:
  void attach(McuLink* link, FanController* fan, ListMailbox* box, NowFn now);
  void boot(bool powerOn);                            // once, after FanController::begin, before any take
  void take(uint32_t gen, bool busy);                 // a LIST_START from the queue
  void tick();                                        // every MCU task pass
  // True with no change ahead (no list, waiting for READY, or the list ended
  // since); else when now plus the kind's room is no later than the change.
  bool mayStart(ListWork kind, uint32_t now) const;
  // The heartbeat: mayStart(BEAT), or a change finished at or after beatDueAt.
  bool beatMay(uint32_t now, uint32_t beatDueAt) const;
  uint8_t  pollAllow(uint32_t now) const;             // POLL_* for FanController::poll(now, allow)
  // pollAllow as FanController::poll's gate (ctx: the runner), asked by each
  // part of a poll as it is about to start.
  static uint8_t pollGate(void* runner, uint32_t now);
  uint32_t waitMs(uint32_t now) const;                // the MCU task's queue wait: at most 50 ms, never past the change
  int  takeOwnPlays();                                // list t lines sent since the last call
  bool endForMaintenance();                           // any task: cancel(MAINTENANCE)

 private:
  // TAKEN: the capture waits for READY; BOOTING: the boot's read waits for READY.
  enum class Step : uint8_t { IDLE, TAKEN, RUNNING, BOOTING };
  uint32_t clock() const;
  void capture();
  // The boot's PlayInfo read (none when the fan is NOMCU) and the boot table's
  // decision for the record from before the reset.
  void decide(bool powerOn);
  // The record's next entry, its first "t" sent at `now` (late: now minus
  // dueAt_). False when the list is no longer this runner's afterwards.
  bool change(uint32_t now);
  bool changeAhead() const;                           // RUNNING, and the list is still the live one
  bool fits(uint32_t now, uint32_t roomMs) const;     // now + roomMs is no later than dueAt_
  // The MCU plays entry cur's clip (full name), playing.
  bool agrees(const char* name, bool playing) const;
  // The taken rule over the PlayInfo readings, and the doubt's read. False
  // when it ended the list.
  bool watch(uint32_t now);
  void end(holofan::ListWhy why);                     // finish(why), and the runner is idle

  McuLink* link_;
  FanController* fan_;
  ListMailbox* box_;
  NowFn now_;
  uint32_t gen_;                                      // the list the runner works on
  uint32_t acceptedAt_;                               // when the mesh task accepted it (BOOTING: when boot ran)
  uint32_t dueAt_;                                    // when the next change is due
  uint32_t lastSend_;                                 // the last list "t" sent
  uint32_t changedAt_;                                // when the last change finished (beatMay)
  uint32_t seenParsed_;                               // FanController::playParsed() already judged
  int ownPlays_;                                      // list t lines sent, for the mirror
  uint8_t misses_;                                    // changes missed in a row
  Step step_;
  bool changeDone_;                                   // a change of this list has finished: changedAt_ holds
  bool doubt_;                                        // the last reading that counted disagreed
  bool loopSent_;                                     // the list's own "i" went out
};
static_assert(std::is_trivially_default_constructible<ListRunner>::value, "a static runner lands in .bss");

}  // namespace fanlogic
#endif
