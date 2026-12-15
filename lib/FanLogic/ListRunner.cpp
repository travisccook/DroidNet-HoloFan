#include "ListRunner.h"
#include <string.h>
#include "ListRecord.h"
#include "ListReport.h"
#include "McuProto.h"

namespace fanlogic {

using holofan::CmdType;
using holofan::FanState;
using holofan::ListRefuse;
using holofan::ListWhy;

namespace {

const char kListLine[] = "s\n";                       // the MCU's card listing
const char* const kPlayTokens[1] = {"play file"};     // "mculog:play file." after a "t"
constexpr uint32_t WAIT_MAX_MS = 50;                  // the MCU task's longest queue wait (waitMs)

bool due(uint32_t now, uint32_t at) { return (int32_t)(now - at) >= 0; }

// The list's distinct slots, in list order, into out (room for LIST_FAN_MAX).
int distinctSlots(const ListRecord& r, uint8_t* out) {
  int n = 0;
  for (int i = 0; i < listEntries(r); i++) {
    bool seen = false;
    for (int k = 0; k < n && !seen; k++) seen = out[k] == r.slot[i];
    if (!seen) out[n++] = r.slot[i];
  }
  return n;
}

}  // namespace

uint32_t listRoomMs(ListWork w) {
  switch (w) {
    case ListWork::BEAT: return LIST_ROOM_BEAT_MS;
    case ListWork::ACTION: return LIST_ROOM_ACTION_MS;
    case ListWork::PLAYINFO: return LIST_ROOM_PLAYINFO_MS;
    case ListWork::SETTINGS: return LIST_ROOM_SETTINGS_MS;
    case ListWork::RAW: return LIST_ROOM_RAW_MS;
    case ListWork::LONG: break;
  }
  return LIST_ROOM_LONG_MS;
}

ListWork listWorkForRaw(const char* line) {
  if (!line) return ListWork::ACTION;
  while (*line == ' ') line++;
  const size_t n = strcspn(line, " \r\n");
  auto is = [line, n](const char* word) { return strlen(word) == n && strncmp(line, word, n) == 0; };
  if (is("get_setting") || is("get_playinfo")) return ListWork::RAW;
  if (is("s") || is("md5")) return ListWork::LONG;
  return ListWork::ACTION;
}

ListWork listWorkForCmd(const holofan::Cmd& c) {
  switch (c.type) {
    case CmdType::BLUETOOTH: case CmdType::CATALOG_REFRESH: case CmdType::PLAY_SLOT:
    case CmdType::PLAY_INDEX:                          // 0.9.23: reads the listing, as PLAY_SLOT
      return ListWork::LONG;
    default:
      return ListWork::ACTION;
  }
}

bool dropOwnPlayLine(const char* line, int& own) {
  if (own <= 0 || !line || !strstr(line, "play file")) return false;
  own--;
  return true;
}

void ListRunner::attach(McuLink* link, FanController* fan, ListMailbox* box, NowFn now) {
  link_ = link;
  fan_ = fan;
  box_ = box;
  now_ = now;
}

uint32_t ListRunner::clock() const { return now_ ? now_() : 0; }

// A record from before the reset is what the mailbox's attach left: STARTING,
// taken, with the record valid. A start the mesh task put since has an
// untaken request and a cleared record, and waits for its own take.
void ListRunner::boot(bool powerOn) {
  if (!box_ || !link_ || !fan_) return;
  const uint32_t gen = box_->gen();
  if (box_->state() != ListState::STARTING || !box_->current(gen) || !listRecordValid(box_->record())) return;
  gen_ = gen;
  acceptedAt_ = clock();                               // the READY wait runs from here
  dueAt_ = 0;
  lastSend_ = 0;
  changedAt_ = 0;
  seenParsed_ = fan_->playParsed();
  misses_ = 0;
  changeDone_ = false;
  doubt_ = false;
  loopSent_ = false;
  if (powerOn || fan_->status().state == FanState::READY) {
    decide(powerOn);                                   // a power-on never waits: NOMCU is mcu=-
    return;
  }
  step_ = Step::BOOTING;
}

// FL§5.12/§5.13 by listBootFor. The read is a poll's (settle if silent); its
// send time is t_ask for the resume's timing. A resume commits the entry the
// MCU plays, due from PlayInfo's progress, and sends no "i": the MCU is in loop
// one already, so loop all seen later is taken, as after the list's own "i".
// A stale generation (a command ended the list first) commits nothing.
void ListRunner::decide(bool powerOn) {
  step_ = Step::IDLE;
  ListMcuView mcu{};
  PlayInfo p;
  uint32_t tAsk = 0;
  if (fan_->status().state == FanState::READY) {
    const int got = fan_->readPlay(p, true, &tAsk);
    mcu.answered = got >= 0;                           // parsed or not, the MCU answered
    mcu.loopKnown = fan_->loopKnown();
    mcu.loopAll = fan_->status().loopAll;
    mcu.playing = got == 1 && p.playing;
    mcu.name = got == 1 ? p.name : nullptr;
  }
  ListRecord& rec = box_->record();
  const ListBoot kind = listBootFor(rec, powerOn, mcu);   // NONE: an end cleared the record meanwhile
  switch (kind) {
    case ListBoot::RESET: end(ListWhy::RESET); return;
    case ListBoot::POWER_SAME: box_->finish(gen_, ListWhy::POWER, ListMcu::SAME); return;
    case ListBoot::POWER_NEW: box_->finish(gen_, ListWhy::POWER, ListMcu::NEW); return;
    case ListBoot::POWER_NOMCU: box_->finish(gen_, ListWhy::POWER, ListMcu::DASH); return;
    case ListBoot::RESUME_CURRENT: case ListBoot::RESUME_NEXT: break;
    case ListBoot::NONE: return;
  }
  const bool current = kind == ListBoot::RESUME_CURRENT;
  const int entry = current ? rec.cur : rec.next;      // the entry the MCU plays
  const uint16_t lap = current ? rec.lap : rec.nextLap;
  uint16_t nextLap = current ? rec.nextLap : lap;
  const int next = current ? rec.next : listNextKept(rec, entry, nextLap);
  const char* name = listNameFor(rec, rec.slot[entry]);
  if (next < 0 || !name) {                             // not reached: listBootFor found entry's name
    end(ListWhy::RESET);
    return;
  }
  const uint32_t dueAt = listResumeDue(tAsk, holofan::listPlayMs(rec.frames[entry], rec.early), p.progress);
  ListReport rep{};
  rep.kind = ListKind::RESUMED;
  rep.pos = (uint8_t)listPosOf(rec, entry);
  rep.count = (uint8_t)listKept(rec);
  rep.slot = rec.slot[entry];
  rep.lap = lap;
  const int32_t left = (int32_t)(dueAt - clock());
  rep.ms = left > 0 ? (uint32_t)left : 0;              // next=: 0 when the change is already due
  const ListProgress pr{(uint8_t)entry, (uint8_t)next, lap, nextLap, dueAt, ListState::PLAYING};
  if (!box_->commit(gen_, pr, &rep)) return;
  fan_->noteOwnClip(name);
  dueAt_ = dueAt;
  lastSend_ = tAsk;                                    // readings count from LIST_READ_AFTER_MS after this read
  seenParsed_ = fan_->playParsed();                    // the boot's own read is no reading
  loopSent_ = true;
  step_ = Step::RUNNING;
}

void ListRunner::take(uint32_t gen, bool busy) {
  if (!box_ || !box_->current(gen)) return;            // an older generation: a newer list or an end came since
  if (busy) {
    box_->refuse(gen, ListRefuse::BUSY);
    return;
  }
  uint32_t acceptedAt = 0;
  if (!box_->take(gen, acceptedAt)) return;
  gen_ = gen;
  acceptedAt_ = acceptedAt;
  dueAt_ = 0;
  lastSend_ = 0;
  changedAt_ = 0;
  seenParsed_ = fan_ ? fan_->playParsed() : 0;
  misses_ = 0;
  changeDone_ = false;
  doubt_ = false;
  loopSent_ = false;
  step_ = Step::TAKEN;
}

void ListRunner::tick() {
  if (step_ == Step::IDLE || !box_ || !link_ || !fan_) return;
  if (!box_->current(gen_)) {                          // ended meanwhile (a command, a lease, another list)
    step_ = Step::IDLE;
    return;
  }
  if (step_ == Step::BOOTING) {                        // the boot's read waits for READY
    if (fan_->status().state == FanState::READY) decide(false);
    else if (due(clock(), acceptedAt_ + LIST_READY_WAIT_MS)) end(ListWhy::RESET);   // no READY in time
    return;
  }
  if (step_ == Step::TAKEN) {
    if (due(clock(), acceptedAt_ + LIST_READY_WAIT_MS)) {   // the MCU was not READY in time
      box_->refuse(gen_, ListRefuse::NOMCU);
      step_ = Step::IDLE;
      return;
    }
    if (fan_->status().state != FanState::READY) return;   // still waiting; the mesh said "waiting"
    capture();
    return;
  }
  if (fan_->status().state == FanState::NOMCU) {       // the poll gave the MCU up
    end(ListWhy::NOMCU);
    return;
  }
  if (loopSent_ && fan_->loopKnown() && fan_->status().loopAll) {   // loop all, set behind the fan's back
    end(ListWhy::TAKEN);
    return;
  }
  if (!watch(clock())) return;
  const uint32_t now = clock();
  if (due(now, dueAt_)) change(now);                   // an overdue change goes at once
}

void ListRunner::end(ListWhy why) {
  box_->finish(gen_, why);
  step_ = Step::IDLE;
}

bool ListRunner::agrees(const char* name, bool playing) const {
  const ListRecord& rec = box_->record();
  if (rec.cur >= listEntries(rec)) return true;        // no clip confirmed yet: nothing to compare with
  const char* want = listNameFor(rec, rec.slot[rec.cur]);
  return !want || (playing && name && strcmp(name, want) == 0);
}

// FL§5.9's taken rule. A reading counts from the first confirmed clip on, when
// asked LIST_READ_AFTER_MS or more after the last list "t" (a change's own
// PlayInfo read never does: change() marks it seen). One that disagrees is a
// doubt, two in a row end the list. The doubt is read again at once when
// PlayInfo's room fits; else once inside the hush, with no settle, until
// LIST_DOUBT_LAST_MS before the change; else (too late) the list ends: no "t"
// goes out on a doubt. The doubt's read must agree; disagreeing, silent or
// unparsed, it ends the list.
bool ListRunner::watch(uint32_t now) {
  const uint32_t parsed = fan_->playParsed();
  if (parsed != seenParsed_) {
    seenParsed_ = parsed;
    const bool counts = box_->record().cur != LIST_NO_ENTRY &&
                        (int32_t)(fan_->playAskedAt() - lastSend_) >= (int32_t)LIST_READ_AFTER_MS;
    if (counts) {
      if (agrees(fan_->playingName(), fan_->status().play == holofan::Play::PLAYING)) {
        doubt_ = false;
      } else if (doubt_) {
        end(ListWhy::TAKEN);                           // two in a row
        return false;
      } else {
        doubt_ = true;
      }
    }
  }
  if (!doubt_) return true;
  PlayInfo p;
  int got;
  if (mayStart(ListWork::PLAYINFO, now)) {
    got = fan_->readPlay(p, true, nullptr);            // at once, as a poll's read
  } else if (fits(now, LIST_DOUBT_LAST_MS)) {
    got = fan_->readPlay(p, false, nullptr);           // the one read inside the hush: no settle after it
  } else {
    end(ListWhy::TAKEN);                               // no read left before the change
    return false;
  }
  seenParsed_ = fan_->playParsed();
  if (got == 1 && agrees(p.name, p.playing)) {
    doubt_ = false;
    return true;
  }
  end(ListWhy::TAKEN);
  return false;
}

// The names, then started, entry 1's change and "i".
void ListRunner::capture() {
  ListRecord& rec = box_->record();
  uint8_t slots[holofan::LIST_FAN_MAX];
  const int n = distinctSlots(rec, slots);
  memset(rec.names, 0, sizeof(rec.names));
  SlotNames names(slots, n, rec.names, sizeof(rec.names));
  if (link_->transactChunks(kListLine, LIST_TIMEOUT_MS, &SlotNames::feedThunk, &names) <= 0) {
    box_->refuse(gen_, ListRefuse::TIMEOUT);
    step_ = Step::IDLE;
    return;
  }
  names.finish();
  if (!names.full() && names.missing() > 0) {          // an "s" reply may go on after a gap
    link_->transactChunks(kListLine, LIST_TIMEOUT_MS, &SlotNames::feedThunk, &names, LIST_QUIET_MS);
    names.finish();
  }
  const int kept = names.full() ? 0 : listKept(rec);
  if (names.full() || kept == 0) {
    box_->refuse(gen_, names.full() ? ListRefuse::NAMES : ListRefuse::NOSLOT);
    step_ = Step::IDLE;
    return;
  }
  uint16_t lap = 1;
  const int first = listNextKept(rec, -1, lap);        // the first kept entry
  const uint32_t now = clock();
  ListReport started{};
  started.kind = ListKind::STARTED;
  started.a = rec.early;
  started.count = (uint8_t)kept;
  const ListProgress p{LIST_NO_ENTRY, (uint8_t)first, 0, 1, now, ListState::STARTING};
  if (!box_->commit(gen_, p, &started)) {
    step_ = Step::IDLE;
    return;
  }
  dueAt_ = now;                                        // late=0 for entry 1 of a start
  step_ = Step::RUNNING;
  if (change(now) && box_->current(gen_)) {            // checked before the list's "i" too
    fan_->execute(holofan::Cmd(CmdType::LOOP, 0), clock());   // "i", once per start
    loopSent_ = true;                                  // loop all seen after this is taken
  }
}

// One change (C2§8.3): the "t" with a drain; "play file" within
// LIST_CONFIRM_MS, then LIST_CONFIRM_LATE_MS more, counts for it (try=1). No
// reply and no byte at all since the send: the same "t" once more, with no
// drain, and LIST_CONFIRM_MS for its reply (try=2). Still nothing: the
// settle, then one PlayInfo read, which confirms it when it names the entry's
// clip. Then the report, and then the settle (the MCU idle before anything
// else): the clip or missed line is in the ring once the change is decided,
// about 3.9 s after the first send at most (C2§5.4): the sum of its wait
// budgets, LIST_CONFIRM_MS + LIST_CONFIRM_LATE_MS + LIST_CONFIRM_MS +
// ACT_SETTLE_MAX_MS + PLAYINFO_TIMEOUT_MS (3.83 s), plus small overruns (each
// UART wait can run about 10 ms over, and the mesh task sends it on its next
// 5 ms pass), however long the MCU talks after it. The closing settle, up to
// ACT_SETTLE_MAX_MS, can delay the next change (late=). Nothing drains
// between the two sends; the generation is checked before each of them.
bool ListRunner::change(uint32_t now) {
  if (!box_->current(gen_)) {                          // checked before every list "t"
    step_ = Step::IDLE;
    return false;
  }
  ListRecord& rec = box_->record();
  const int entry = rec.next;
  const uint16_t lap = rec.nextLap;
  const char* name = listNameFor(rec, rec.slot[entry]);
  char line[MCU_LINE_MAX];
  const char* args[1] = {name};
  if (!name || buildLine("t", args, 1, line, sizeof(line)) < 0) {   // a pool name always builds
    box_->finish(gen_, ListWhy::FAILED);
    step_ = Step::IDLE;
    return false;
  }
  const uint32_t late = due(now, dueAt_) ? now - dueAt_ : 0;   // capture made entry 1 of a start due now
  link_->drainSend(line);
  ownPlays_++;
  const uint32_t rx = link_->rxCount();
  uint32_t lastSent = now;                             // ms= runs from the last "t" sent
  uint8_t tries = 1;
  bool confirmed = link_->expect(nullptr, kPlayTokens, 1, LIST_CONFIRM_MS) >= 0 ||
                   link_->expect(nullptr, kPlayTokens, 1, LIST_CONFIRM_LATE_MS) >= 0;
  if (!confirmed && link_->rxCount() == rx) {          // a silent MCU: one resend; a talking one gets none
    if (!box_->current(gen_)) {                        // a person's command came: nothing more goes out
      link_->collect(nullptr, 0, ACT_SETTLE_QUIET_MS, ACT_SETTLE_MAX_MS);   // the MCU idle for it
      step_ = Step::IDLE;
      return false;
    }
    lastSent = clock();
    link_->send(line);
    ownPlays_++;
    tries = 2;
    confirmed = link_->expect(nullptr, kPlayTokens, 1, LIST_CONFIRM_MS) >= 0;
  }
  uint32_t answeredAt = clock();
  bool byPlayInfo = false;
  if (!confirmed) {
    link_->collect(nullptr, 0, ACT_SETTLE_QUIET_MS, ACT_SETTLE_MAX_MS);
    // The "t" is the fan's own whatever PlayInfo shows: this read must not
    // report the list's change (or the clip still playing) as UNPROMPTED.
    fan_->noteOwnClip(name);
    PlayInfo p;
    const bool parsed = fan_->readPlay(p, false, nullptr) == 1;
    answeredAt = clock();                              // PlayInfo answered, or timed out
    confirmed = byPlayInfo = parsed && strcmp(p.name, name) == 0;
  }
  lastSend_ = lastSent;
  seenParsed_ = fan_->playParsed();                    // the change's own PlayInfo read is no reading
  doubt_ = false;

  ListReport rep{};
  rep.pos = (uint8_t)listPosOf(rec, entry);
  rep.count = (uint8_t)listKept(rec);
  rep.slot = rec.slot[entry];
  rep.lap = lap;
  rep.late = listClampMs(late);
  rep.ms = listClampMs(answeredAt - lastSent);
  uint16_t nextLap = lap;
  const int next = listNextKept(rec, entry, nextLap);
  bool live;                                           // the list is still this runner's
  if (confirmed) {
    fan_->noteOwnClip(name);
    misses_ = 0;
    dueAt_ = now + holofan::listPlayMs(rec.frames[entry], rec.early);   // from the first send
    rep.kind = ListKind::CLIP;
    rep.a = tries;
    rep.b = byPlayInfo ? 1 : 0;
    const ListProgress p{(uint8_t)entry, (uint8_t)next, lap, nextLap, dueAt_, ListState::PLAYING};
    live = box_->commit(gen_, p, &rep);
  } else {
    dueAt_ = answeredAt + LIST_FAIL_GAP_MS;            // the clip before keeps looping
    rep.kind = ListKind::MISSED;
    const ListState state = rec.cur == LIST_NO_ENTRY ? ListState::STARTING : ListState::PLAYING;
    const ListProgress p{rec.cur, (uint8_t)next, rec.lap, nextLap, dueAt_, state};
    live = box_->commit(gen_, p, &rep);
    if (live && ++misses_ >= LIST_FAIL_MAX) {
      box_->finish(gen_, ListWhy::FAILED);             // LIST_FAIL_MAX missed in a row
      live = false;
    }
  }
  if (!live) step_ = Step::IDLE;
  // After the report, so a talking MCU cannot hold the line back: the MCU idle before anything else.
  link_->collect(nullptr, 0, ACT_SETTLE_QUIET_MS, ACT_SETTLE_MAX_MS);
  changedAt_ = clock();                                // a heartbeat held by the hush may run now
  changeDone_ = true;
  return live;
}

bool ListRunner::changeAhead() const { return step_ == Step::RUNNING && box_ && box_->current(gen_); }

bool ListRunner::fits(uint32_t now, uint32_t roomMs) const { return (int32_t)(dueAt_ - (now + roomMs)) >= 0; }

bool ListRunner::mayStart(ListWork kind, uint32_t now) const {
  return !changeAhead() || fits(now, listRoomMs(kind));
}

// A heartbeat the hush held runs right after the next change (FL§5.8), so with
// clips shorter than its room it is never more than about one change late.
bool ListRunner::beatMay(uint32_t now, uint32_t beatDueAt) const {
  return mayStart(ListWork::BEAT, now) || (changeDone_ && due(changedAt_, beatDueAt));
}

// The settings read and the PlayInfo read each by their room (asked again,
// through pollGate, when the PlayInfo read is about to start). The first
// settings read after a clip lease also runs the restore: up to two actions
// ("m", "k"), each settling for up to ACT_SETTLE_MAX_MS, so it needs the long
// room (its worst case can still pass it; loop one keeps that harmless). The
// Bluetooth switch waits until no list is left.
uint8_t ListRunner::pollAllow(uint32_t now) const {
  uint8_t allow = 0;
  const ListWork settings = fan_ && fan_->restorePending() ? ListWork::LONG : ListWork::SETTINGS;
  if (mayStart(settings, now)) allow |= POLL_SETTINGS;
  if (mayStart(ListWork::PLAYINFO, now)) allow |= POLL_PLAYINFO;
  if (!box_ || box_->state() == ListState::IDLE) allow |= POLL_BLE;
  return allow;
}

uint8_t ListRunner::pollGate(void* runner, uint32_t now) {
  return static_cast<const ListRunner*>(runner)->pollAllow(now);
}

// At most WAIT_MAX_MS, and never past the due change.
uint32_t ListRunner::waitMs(uint32_t now) const {
  if (!changeAhead()) return WAIT_MAX_MS;
  if (due(now, dueAt_)) return 0;
  const uint32_t left = dueAt_ - now;
  return left < WAIT_MAX_MS ? left : WAIT_MAX_MS;
}

int ListRunner::takeOwnPlays() {
  const int n = ownPlays_;
  ownPlays_ = 0;
  return n;
}

bool ListRunner::endForMaintenance() { return box_ && box_->cancel(ListWhy::MAINTENANCE); }

}  // namespace fanlogic
