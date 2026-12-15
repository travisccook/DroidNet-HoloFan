#include "FanController.h"
#include <stdio.h>
#include <string.h>

namespace fanlogic {

using holofan::CmdType;
using holofan::FanState;

// A 32-name listing is about 450 bytes. A longer one is cut here: the catalog
// then holds the names that fit, and the rest is drained (settleIfCut).
static constexpr size_t REPLY_BUF = 1024;
enum : uint8_t { OV_VOLUME = 1, OV_LOOP = 2, OV_BRIGHTNESS = 4, OV_CLIP = 8 };   // overridden_ bits

// A clip name as it may go into a mesh reply or an RTERM line: plain ASCII
// without spaces or '^' (the WCB reply delimiter), anything else as '?'.
static void meshSafe(char* s) {
  for (; *s; s++) {
    unsigned char b = (unsigned char)*s;
    if (b < 0x21 || b > 0x7E || b == '^') *s = '?';
  }
}

// `name` cut to `size - 1` bytes and made meshSafe, into out.
static const char* meshSafeCopy(const char* name, char* out, size_t size) {
  strncpy(out, name, size - 1);
  out[size - 1] = '\0';
  meshSafe(out);
  return out;
}

void FanController::setErr(const char* e) {
  strncpy(st_.err, e, sizeof(st_.err) - 1);
  st_.err[sizeof(st_.err) - 1] = '\0';
}

static void appendf(char* out, size_t size, const char* fmt, const char* a, const char* b) {
  size_t n = strlen(out);
  if (n + 1 >= size) return;
  snprintf(out + n, size - n, fmt, n ? " " : "", a, b);
}

static void appendNum(char* out, size_t size, const char* name, int a, int b) {
  char x[12], y[12], fmt[24];
  snprintf(x, sizeof(x), "%d", a);
  snprintf(y, sizeof(y), "%d", b);
  snprintf(fmt, sizeof(fmt), "%%s%s %%s->%%s", name);
  appendf(out, size, fmt, x, y);
}

// The fields of `now` that differ from `was`, in a fixed order.
static void diffSettings(const Settings& was, const Settings& now, char* out, size_t size) {
  if (was.ble != now.ble) appendf(out, size, "%sble %s->%s", was.ble ? "on" : "off", now.ble ? "on" : "off");
  if (was.loopAll != now.loopAll)
    appendf(out, size, "%sloop %s->%s", was.loopAll ? "all" : "one", now.loopAll ? "all" : "one");
  if (was.brightness != now.brightness) appendNum(out, size, "br", was.brightness, now.brightness);
  if (was.volume != now.volume) appendNum(out, size, "vol", was.volume, now.volume);
  if (was.angle != now.angle) appendNum(out, size, "angle", was.angle, now.angle);
}

bool FanController::querySettings(char* diff, size_t diffSize) {
  char line[MCU_LINE_MAX], reply[REPLY_BUF] = {0};
  if (buildLine("get_setting", nullptr, 0, line, sizeof(line)) < 0) return false;
  link_.transact(line, "setting ", SETTING_TIMEOUT_MS, reply, sizeof(reply));
  Settings s;
  if (!parseSetting(reply, s)) {
    settle(QUERY_SETTLE_QUIET_MS, QUERY_SETTLE_MAX_MS);   // it may still be chewing on the line
    return false;
  }
  if (diff && diffSize && baseValid_) diffSettings(base_, s, diff, diffSize);
  if (!s.loopAll && (!baseValid_ || base_.loopAll)) clipKnown_ = false;   // loop one starts a fresh clip baseline
  if (muted_ && s.volume != 1) muted_ = false;      // someone changed it since our mute
  settingsRead_ = true;
  loopKnown_ = true;
  if (bleStuck_ && s.ble == (bleWant_ == 1)) bleStuck_ = false;   // it took after all: watch it again
  base_ = s;
  baseValid_ = true;
  st_.brightness = s.brightness;
  st_.volume = s.volume;
  st_.loopAll = s.loopAll;
  answered_ = true;
  return true;
}

void FanController::report(const char* text) {
  if (!text[0]) return;
  unpromptedCount_++;
  size_t n = strlen(unprompted_);
  snprintf(unprompted_ + n, sizeof(unprompted_) - n, "%s%s", n ? "; " : "", text);
}

bool FanController::takeUnprompted(char* out, size_t size) {
  if (!unprompted_[0] || size == 0) return false;
  strncpy(out, unprompted_, size - 1);
  out[size - 1] = '\0';
  unprompted_[0] = '\0';
  return true;
}

bool FanController::switchBle() {
  const bool want = bleWant_ == 1;
  for (int i = 0; i < 2; i++) {                  // one resend: the MCU drops input while busy (as setVolumeChecked)
    if (!act(want ? "c" : "d")) return false;
    bool read = false;
    for (int r = 0; r < VOLUME_READS && !read; r++) read = querySettings();
    if (!read) { baseValid_ = false; return false; }   // unverified: the next read tries again
    if (base_.ble == want) return true;
  }
  bleStuck_ = true;
  char text[UNPROMPTED_MAX];
  snprintf(text, sizeof(text), "ble did not switch %s (MCU reports %s)", want ? "on" : "off", base_.ble ? "on" : "off");
  report(text);
  return false;
}

void FanController::beginLease() {
  if (restoreArmed_ || clipPending_) { freshSnapshot_ = false; return; }   // keep the pending snapshot
  pre_ = PreLease();
  pre_.valid = st_.state == FanState::READY;
  strncpy(pre_.clip, playing_, sizeof(pre_.clip) - 1);
  pre_.playing = st_.play == holofan::Play::PLAYING;
  pre_.loopAll = st_.loopAll;
  pre_.loopKnown = settingsRead_;
  pre_.volume = st_.volume;
  pre_.brightness = settingsRead_ ? st_.brightness : 0;
  freshSnapshot_ = true;
}

void FanController::endLease(bool changed) {
  if (!changed) return;                          // nothing to put back (a pending restore stays)
  if (freshSnapshot_) overridden_ = 0;           // else commands between the leases still win
  restoreArmed_ = pre_.valid;
  clipPending_ = false;
  deadlineSet_ = false;                          // set at the first poll (now_ is stale during a lease)
  soonTries_ = SOON_TRIES;
}

static void appendWord(char* out, size_t size, const char* word) {
  size_t n = strlen(out);
  if (n + 1 < size) snprintf(out + n, size - n, "%s%s", n ? " " : "", word);
}

void FanController::reportLease(const char* text) {
  if (!text[0]) return;
  size_t n = strlen(leaseReport_);
  snprintf(leaseReport_ + n, sizeof(leaseReport_) - n, "%s%s", n ? "; " : "", text);
}

bool FanController::takeLeaseReport(char* out, size_t size) {
  if (!leaseReport_[0] || size == 0) return false;
  strncpy(out, leaseReport_, size - 1);
  out[size - 1] = '\0';
  leaseReport_[0] = '\0';
  return true;
}

void FanController::restoreSettingsAfterLease() {
  char done[UNPROMPTED_MAX] = {0}, w[24], num[12];
  loopChangedByMcu_ = pre_.loopKnown && st_.loopAll != pre_.loopAll;
  const int vol = pre_.volume >= 1 && pre_.volume <= VOLUME_MAX ? pre_.volume : volWant_;   // not known then: the wanted one
  if (!(overridden_ & OV_VOLUME) && st_.volume != vol) {
    snprintf(num, sizeof(num), "%d", vol);
    if (act("m", num)) {
      st_.volume = base_.volume = vol;
      snprintf(w, sizeof(w), "vol %d", vol);
      appendWord(done, sizeof(done), w);
    }
  }
  if (!(overridden_ & OV_LOOP) && pre_.loopKnown && st_.loopAll != pre_.loopAll && act(pre_.loopAll ? "j" : "i")) {
    st_.loopAll = base_.loopAll = pre_.loopAll;
    if (!pre_.loopAll) clipKnown_ = false;
    appendWord(done, sizeof(done), pre_.loopAll ? "loop all" : "loop one");
  }
  if (!(overridden_ & OV_BRIGHTNESS) && pre_.brightness >= 1 && pre_.brightness <= 3 &&
      st_.brightness != pre_.brightness) {
    snprintf(num, sizeof(num), "%d", pre_.brightness);
    if (act("k", num)) {
      st_.brightness = base_.brightness = pre_.brightness;
      snprintf(w, sizeof(w), "br %d", pre_.brightness);
      appendWord(done, sizeof(done), w);
    }
  }
  if (done[0]) {
    char text[UNPROMPTED_MAX];
    snprintf(text, sizeof(text), "restored %.80s", done);
    reportLease(text);
  }
}

int FanController::clipOnCard(const char* name) {
  char line[MCU_LINE_MAX];
  if (buildLine("s", nullptr, 0, line, sizeof(line)) < 0) return -1;
  SlotFinder f(name);
  if (link_.transactChunks(line, LIST_TIMEOUT_MS, &SlotFinder::feedThunk, &f) <= 0) return -1;
  f.finish();
  return f.found() ? 1 : 0;
}

// The clip part of a restore (after the settings part): one try per poll.
void FanController::restoreClip() {
  if (!clipPending_) return;
  if ((overridden_ & OV_CLIP) || !pre_.clip[0]) { clipPending_ = false; return; }
  bool parsed = refreshPlay() && lastPlayParsed_;
  if (!parsed) {                                 // where is it? ask again at the next poll
    if (++clipTries_ >= CLIP_RESTORE_TRIES) clipPending_ = false;
    return;
  }
  bool playing = st_.play == holofan::Play::PLAYING;
  if (pre_.playing && pre_.loopAll && st_.loopAll && playing && !loopChangedByMcu_) {
    clipPending_ = false;                        // loop all moves on by itself: any clip is right
    return;
  }
  bool sameClip = strcmp(playing_, pre_.clip) == 0;
  if (sameClip && playing == pre_.playing) { clipPending_ = false; return; }
  char w[holofan::CLIP_NAME_MAX + 24];
  if (!(sameClip && !pre_.playing)) {            // the clip itself must change
    int on = clipOnCard(pre_.clip);
    if (on < 0) {
      if (++clipTries_ >= CLIP_RESTORE_TRIES) clipPending_ = false;
      return;
    }
    if (on == 0) { clipPending_ = false; return; }   // deleted, or a format
    expectClip_ = true;
    expectClipUntil_ = now_ + EXPECT_CLIP_MS;
    if (!act("t", pre_.clip)) { clipPending_ = false; return; }
  }
  if (!pre_.playing) act("h");                   // it was paused (or idle) before the lease
  char shown[41];
  snprintf(w, sizeof(w), "restored clip %s%s", meshSafeCopy(pre_.clip, shown, sizeof(shown)),
           pre_.playing ? "" : " (paused)");
  reportLease(w);
  clipPending_ = false;
}

void FanController::forgetBaseline() {
  overridden_ = 0xFF;                            // a raw line wins over a pending restore
  baseValid_ = false;
  clipKnown_ = false;
  nextSettings_ = now_;                          // new baseline at the next poll
  expectClip_ = true;
  expectClipUntil_ = now_ + EXPECT_CLIP_MS;
}

// Every SETTINGS_POLL_MS while READY (and soon after a clip lease): report
// what changed behind our back.
void FanController::periodicSettings(uint32_t now, bool bleOk) {
  if (restoreArmed_ || clipPending_) {
    if (!deadlineSet_) { restoreDeadline_ = now + RESTORE_MAX_MS; deadlineSet_ = true; }
    else if (due(now, restoreDeadline_)) { restoreArmed_ = false; clipPending_ = false; }
  }
  if (clipPending_ && !restoreArmed_) restoreClip();   // a retry of the clip part
  bool soon = soonTries_ > 0;
  if (!soon && !due(now, nextSettings_)) return;
  nextSettings_ = now + SETTINGS_POLL_MS;
  char diff[UNPROMPTED_MAX] = {0};
  const bool bleWasOff = baseValid_ && !base_.ble;
  if (!querySettings(diff, sizeof(diff))) {
    if (soon) soonTries_--;
    return;
  }
  soonTries_ = 0;
  // Bluetooth back on and volume 3 at once: the MCU restarted by itself, so
  // this is a connect. A person's remote changes the volume alone.
  if (!restoreArmed_ && bleWasOff && base_.ble && st_.volume == VOLUME_MAX && volWant_ != VOLUME_MAX) volDue_ = loopDue_ = true;
  bool late = !bootSettingsKnown_ && bootDone_;
  if (late) {                                    // READY came through PlayInfo alone: the boot record gets this
    bootSettingsKnown_ = true;
    bootSettingsLate_ = true;
    bootSettings_ = base_;
  }
  bool bleOff = bleWant_ >= 0 && !bleStuck_ && baseValid_ && base_.ble != (bleWant_ == 1);
  if (bleOff && !bleOk) bleDue_ = true;          // poll() runs it once POLL_BLE is allowed
  else if (bleOff && switchBle()) {
    size_t n = strlen(diff);
    if (n) snprintf(diff + n, sizeof(diff) - n, " (switched %s)", bleWant_ ? "on" : "off");
    else snprintf(diff, sizeof(diff), "ble %s (switched %s)", bleWant_ ? "off" : "on", bleWant_ ? "on" : "off");
  }
  if (late) bootLate_ = true;
  if (!restoreArmed_) { report(diff); return; }
  restoreArmed_ = false;                         // the first read after a clip lease
  if (diff[0]) reportLease(diff);
  restoreSettingsAfterLease();
  clipPending_ = true;
  clipTries_ = 0;
  restoreClip();
  if (diff[0] || leaseReport_[0]) leaseChanges_++;
}

int FanController::readPlay(PlayInfo& p, bool settleIfSilent, uint32_t* askedAt) {
  char line[MCU_LINE_MAX], reply[REPLY_BUF] = {0};
  if (buildLine("get_playinfo", nullptr, 0, line, sizeof(line)) < 0) return -1;
  playAskedAt_ = timeNow();
  if (askedAt) *askedAt = playAskedAt_;
  link_.transact(line, "PlayInfo ", PLAYINFO_TIMEOUT_MS, reply, sizeof(reply));
  bool alive = strstr(reply, "PlayInfo") != nullptr;   // proof of life even if it does not parse
  lastPlayParsed_ = false;
  if (alive) answered_ = true;
  else if (settleIfSilent) settle(QUERY_SETTLE_QUIET_MS, QUERY_SETTLE_MAX_MS);
  if (!parsePlayInfo(reply, p)) return alive ? 0 : -1;
  lastPlayParsed_ = true;
  playParsed_++;
  if (expectClip_ && due(timeNow(), expectClipUntil_)) expectClip_ = false;
  if (clipKnown_ && baseValid_ && !expectClip_ && !st_.loopAll && p.name[0] && playing_[0] &&
      strcmp(playing_, p.name) != 0) {
    char text[UNPROMPTED_MAX], was[41], now[41];
    snprintf(text, sizeof(text), "clip %s->%s", meshSafeCopy(playing_, was, sizeof(was)),
             meshSafeCopy(p.name, now, sizeof(now)));
    report(text);
  }
  clipKnown_ = p.name[0] != '\0';
  strcpy(playing_, p.name);
  strncpy(st_.fileName, p.name, sizeof(st_.fileName) - 1);
  st_.fileName[sizeof(st_.fileName) - 1] = '\0';
  meshSafe(st_.fileName);                              // replies are plain ASCII, no '^' (WCB reply delimiter)
  st_.play = p.playing ? holofan::Play::PLAYING : holofan::Play::IDLE;
  st_.progress = p.progress;
  st_.total = p.total;
  updateIndex();
  return 1;
}

const char* FanController::playingName() const { return playing_; }
bool FanController::loopKnown() const { return loopKnown_; }
uint32_t FanController::playParsed() const { return playParsed_; }
uint32_t FanController::playAskedAt() const { return playAskedAt_; }
bool FanController::restorePending() const { return restoreArmed_ || clipPending_; }
void FanController::setClock(NowFn now) { clock_ = now; }

void FanController::noteOwnClip(const char* name) {
  if (!name) return;
  strncpy(playing_, name, sizeof(playing_) - 1);
  playing_[sizeof(playing_) - 1] = '\0';
  clipKnown_ = playing_[0] != '\0';             // the baseline the next PlayInfo is compared with
  meshSafeCopy(playing_, st_.fileName, sizeof(st_.fileName));
  st_.play = holofan::Play::PLAYING;
  updateIndex();
  expectClip_ = true;                            // as for a "t" a command sent
  expectClipUntil_ = timeNow() + EXPECT_CLIP_MS;
  overridden_ |= OV_CLIP;                        // a pending restore's clip part must not put the old one back
}

// A settings read with POLL_BLE left out found the switch due: run it now.
void FanController::switchBleIfDue() {
  if (!bleDue_) return;
  bleDue_ = false;
  if (bleWant_ < 0 || bleStuck_ || !baseValid_ || base_.ble == (bleWant_ == 1)) return;
  if (!switchBle()) return;
  char text[UNPROMPTED_MAX];
  snprintf(text, sizeof(text), "ble %s (switched %s)", bleWant_ ? "off" : "on", bleWant_ ? "on" : "off");
  report(text);
}

void FanController::refreshCatalog() {
  char line[MCU_LINE_MAX], reply[REPLY_BUF] = {0};
  if (buildLine("s", nullptr, 0, line, sizeof(line)) < 0) return;
  bool answered = false;
  char name[holofan::CLIP_NAME_MAX + 1];
  for (int i = 0; i < LIST_READS; i++) {
    if (i) settle(QUERY_SETTLE_QUIET_MS, QUERY_SETTLE_MAX_MS);   // the MCU was busy: let it finish
    int n = link_.transact(line, nullptr, LIST_TIMEOUT_MS, reply, sizeof(reply));
    if (n <= 0) continue;
    answered = true;
    settleIfCut(link_, n, sizeof(reply));   // a listing longer than the buffer is still being printed
    const char* p = reply;
    if (nextClipName(p, name, sizeof(name))) break;
  }
  if (!answered) {
    setErr("timeout");                 // keep the old catalog
    return;
  }
  parseList(reply, cat_);              // no name in any answer: an empty card
  updateIndex();
  setErr("none");
}

void FanController::updateIndex() {
  st_.fileIndex = 0;
  for (int i = 0; i < cat_.count; i++)
    if (playing_[0] && strcmp(cat_.entries[i].name, playing_) == 0) { st_.fileIndex = i + 1; return; }
}

bool FanController::act(const char* cmd, const char* arg) {
  char line[MCU_LINE_MAX];
  const char* args[1] = {arg};
  if (buildLine(cmd, args, arg ? 1 : 0, line, sizeof(line)) < 0) { setErr("badname"); return false; }
  if (!link_.send(line)) { setErr("txfail"); return false; }
  link_.collect(nullptr, 0, ACT_SETTLE_QUIET_MS, ACT_SETTLE_MAX_MS);   // its "mculog:" line, if any, is logged
  setErr("none");
  return true;
}

int FanController::formatBoot(char* out, size_t size) const {
  if (size == 0) return -1;
  int n;
  if (bootSettingsKnown_) {
    n = snprintf(out, size, bootSettingsLate_ ? "[fan] MCU first settings (read late): ble %s, loop %s, br %d, vol %d, angle %d"
                                              : "[fan] MCU at connect: ble %s, loop %s, br %d, vol %d, angle %d",
                 bootSettings_.ble ? "on" : "off", bootSettings_.loopAll ? "all" : "one", bootSettings_.brightness,
                 bootSettings_.volume, bootSettings_.angle);
  } else {
    n = snprintf(out, size, "[fan] MCU at connect: settings not read");
  }
  if (n < 0 || (size_t)n >= size) return -1;
  char clip[sizeof(bootClip_)];
  if (bootPlayKnown_)
    n += snprintf(out + n, size - (size_t)n, "; playing %s %d/%d", meshSafeCopy(bootClip_, clip, sizeof(clip)),
                  bootProgress_, bootTotal_);
  else n += snprintf(out + n, size - (size_t)n, "; clip ?");
  return (n < 0 || (size_t)n >= size) ? -1 : n;
}

int FanController::setVolumeChecked(int v) {
  if (v < 1 || v > 3) return 0;
  char num[12];
  snprintf(num, sizeof(num), "%d", v);
  if (st_.state != FanState::READY) {            // NOMCU: still send it, with no read-back
    char line[MCU_LINE_MAX];
    const char* args[1] = {num};
    if (buildLine("m", args, 1, line, sizeof(line)) > 0 && link_.send(line)) {
      baseValid_ = false;                        // unread: the next read is a new baseline
      settle(ACT_SETTLE_QUIET_MS, ACT_SETTLE_MAX_MS);
    }
    return 0;
  }
  if (v != 1) muted_ = false;
  overridden_ |= OV_VOLUME;                      // wins over a pending restore
  return setAndReadVolume(v) ? st_.volume : 0;
}

bool FanController::setAndReadVolume(int v) {
  char num[12];
  snprintf(num, sizeof(num), "%d", v);
  for (int i = 0; i < 2; i++) {
    if (!act("m", num)) return false;
    st_.volume = v;                              // the read-back corrects it
    bool read = false;
    for (int r = 0; r < VOLUME_READS && !read; r++) read = querySettings();
    if (!read) { st_.volume = 0; baseValid_ = false; return false; }   // unknown: poll() reads it again
    if (st_.volume == v) return true;
  }                                              // it reported another volume: "m" was dropped
  return true;
}

// A connect found the MCU at some volume (3 after a power-up): set the wanted
// one. Waits while the volume is unknown (READY through PlayInfo alone) or
// the read-back stayed silent; an MCU that keeps another volume is reported
// once and left alone.
void FanController::pinVolumeIfDue() {
  if (!volDue_ || !baseValid_) return;
  if (st_.volume != volWant_) {
    if (!setAndReadVolume(volWant_)) return;     // still due: the next settings read comes first
    if (st_.volume != volWant_) {
      char text[UNPROMPTED_MAX];
      snprintf(text, sizeof(text), "volume did not go to %d (MCU reports %d)", volWant_, st_.volume);
      report(text);
    }
  }
  volDue_ = false;
  // 0.9.26: then the loop mode, once known (the MCU comes up in loop all).
  if (loopDue_ && loopKnown_ && st_.loopAll != loopAllWant_) {
    if (!act(loopAllWant_ ? "j" : "i")) return;   // still due
    st_.loopAll = base_.loopAll = loopAllWant_;
    if (!loopAllWant_) clipKnown_ = false;       // loop one: the next PlayInfo is the clip baseline
  }
  if (loopKnown_) loopDue_ = false;
}

void FanController::becomeReady(uint32_t now, bool bleOk) {
  st_.state = FanState::READY;
  misses_ = 0;
  bool first = !bootDone_;
  if (first) {                                   // what the MCU said at connect
    bootSettingsKnown_ = baseValid_;
    bootSettings_ = base_;
  }
  volDue_ = true;                                // the sound first: it is at 3 after a power-up
  loopDue_ = true;                               // then loop one: it is in loop all after a power-up
  if (bleOk) pinVolumeIfDue();
  if (bleWant_ >= 0 && !bleStuck_ && baseValid_ && base_.ble != (bleWant_ == 1)) {
    if (bleOk) switchBle();
    else bleDue_ = true;
  }
  nextSettings_ = now + SETTINGS_POLL_MS;
  refreshCatalog();
  refreshPlay();
  if (first) {
    bootPlayKnown_ = playing_[0] != '\0';
    strncpy(bootClip_, playing_, sizeof(bootClip_) - 1);
    bootProgress_ = st_.progress;
    bootTotal_ = st_.total;
    bootDone_ = true;
  }
  nextPoll_ = now + POLL_MS;
}

void FanController::markNoLink() {
  st_.state = FanState::NOMCU;
  st_.play = holofan::Play::UNKNOWN;
  setErr("nouart");
}

// Not READY: is the MCU there at all? get_setting first; if it stays silent
// a PlayInfo reply also proves it is alive (it can stop answering
// get_setting while it plays, e.g. after the C2 rebooted under it).
bool FanController::recover(char* diff, size_t diffSize) {
  if (querySettings(diff, diffSize)) return true;
  tries_++;
  if (refreshPlay()) return true;
  tries_++;
  return false;
}

void FanController::begin(uint32_t now) {
  now_ = now;
  link_.wake();
  settle(QUERY_SETTLE_QUIET_MS, QUERY_SETTLE_MAX_MS);   // let it finish the wake bytes first
  for (int i = 0; i < SETTING_TRIES - 1; i++) {
    if (querySettings()) { becomeReady(now); return; }
    tries_++;
  }
  if (recover()) { becomeReady(now); return; }
  st_.state = FanState::NOMCU;
  setErr("nomcu");
  nextPoll_ = now + NOMCU_RETRY_MS;
}

namespace {
uint8_t fixedAllow(void* allow, uint32_t) { return *static_cast<const uint8_t*>(allow); }
}  // namespace

void FanController::poll(uint32_t now, uint8_t allow) { poll(now, &fixedAllow, &allow); }

void FanController::poll(uint32_t now, PollGate gate, void* ctx) {
  now_ = now;
  if (!due(now, nextPoll_)) return;
  uint8_t allow = gate(ctx, now);
  const bool bleOk = (allow & POLL_BLE) != 0;
  if (st_.state == FanState::NOMCU) {
    if (!(allow & POLL_SETTINGS)) return;            // the retry stays due
    link_.wake();                                    // in case its parser holds a partial line
    settle(QUERY_SETTLE_QUIET_MS, QUERY_SETTLE_MAX_MS);
    char diff[UNPROMPTED_MAX] = {0};
    if (recover(diff, sizeof(diff))) {
      setErr("none");
      becomeReady(now, bleOk);
      if (diff[0]) {
        char text[UNPROMPTED_MAX];
        snprintf(text, sizeof(text), "after NOMCU: %.70s", diff);
        report(text);
      }
    } else {
      nextPoll_ = now + NOMCU_RETRY_MS;
    }
    return;
  }
  if (allow & POLL_SETTINGS) {
    periodicSettings(now, bleOk);
    allow = gate(ctx, timeNow());                    // the settings read took its time: the rest asks again
  }
  if (allow & POLL_BLE) {
    pinVolumeIfDue();
    switchBleIfDue();
  }
  if (!(allow & POLL_PLAYINFO)) return;              // the PlayInfo read stays due
  if (refreshPlay()) misses_ = 0;
  else if (++misses_ >= POLL_MISSES_NOMCU) {
    st_.state = FanState::NOMCU;
    st_.play = holofan::Play::UNKNOWN;
    setErr("nomcu");
    nextPoll_ = now + NOMCU_RETRY_MS;
    return;
  }
  nextPoll_ = now + POLL_MS;
}

void FanController::execute(const holofan::Cmd& c, uint32_t now) {
  switch (c.type) {
    case CmdType::NONE: case CmdType::STATUS: case CmdType::CATALOG_DUMP:
    case CmdType::POWER_ON: case CmdType::POWER_OFF:
    case CmdType::LIST_START:                      // the list runner's, not an MCU action
      return;
    default:
      break;
  }
  now_ = now;
  if (c.type == CmdType::BLUETOOTH) wantBluetooth(c.param != 0);   // remembered even while NOMCU
  if (st_.state != FanState::READY) { setErr("nomcu"); return; }
  char num[12];
  snprintf(num, sizeof(num), "%d", c.param);
  bool playback = false;
  switch (c.type) {                                // a clip change we ask for is not "unprompted"
    case CmdType::PLAY_INDEX: case CmdType::PLAY_SLOT: case CmdType::NEXT: case CmdType::PREV:
      expectClip_ = true;
      expectClipUntil_ = now + EXPECT_CLIP_MS;
      break;
    default:
      break;
  }
  switch (c.type) {                                // after a lease, our commands win over the restore
    case CmdType::PLAY_INDEX: case CmdType::PLAY_SLOT: case CmdType::NEXT: case CmdType::PREV:
    case CmdType::PAUSE:
      overridden_ |= OV_CLIP; break;
    case CmdType::LOOP: overridden_ |= OV_LOOP; loopDue_ = false; loopAllWant_ = c.param != 0; break;
    case CmdType::VOLUME: case CmdType::MUTE: case CmdType::UNMUTE: overridden_ |= OV_VOLUME; volDue_ = false; break;
    case CmdType::BRIGHTNESS: overridden_ |= OV_BRIGHTNESS; break;
    default: break;
  }
  switch (c.type) {
    case CmdType::PLAY_INDEX:
      if (c.param < 1 || c.param > cat_.count) { setErr("badindex"); return; }
      // Only "t": the MCU drops a "t" that follows "a" (switcher on) at once.
      playback = act("t", cat_.entries[c.param - 1].name);
      break;
    case CmdType::PLAY_SLOT: {                     // the full listing, not the 32-entry catalog
      char line[MCU_LINE_MAX];
      if (buildLine("s", nullptr, 0, line, sizeof(line)) < 0) return;
      SlotFinder f(c.param);
      bool answered = false;
      for (int i = 0; i < LIST_READS && !f.sawClip(); i++) {   // no name at all: the MCU was busy, ask again
        if (i) settle(QUERY_SETTLE_QUIET_MS, QUERY_SETTLE_MAX_MS);
        if (link_.transactChunks(line, LIST_TIMEOUT_MS, &SlotFinder::feedThunk, &f) > 0) answered = true;
        f.finish();
      }
      if (!f.found()) { setErr(answered ? "noslot" : "timeout"); return; }
      playback = act("t", f.name());               // "t" only, as PLAY_INDEX
      break;
    }
    case CmdType::PAUSE: playback = act("h"); break;
    case CmdType::NEXT:  playback = act("f"); break;
    case CmdType::PREV:  playback = act("e"); break;
    case CmdType::BRIGHTNESS:
      if (c.param < 1 || c.param > 3) { setErr("badlevel"); return; }
      if (act("k", num)) { st_.brightness = c.param; base_.brightness = c.param; }
      break;
    case CmdType::VOLUME: {
      if (c.param < 1 || c.param > 3) { setErr("badlevel"); return; }
      if (act("m", num)) { st_.volume = base_.volume = volWant_ = c.param; muted_ = false; }
      break;
    }
    case CmdType::MUTE:                            // volume 1 is the MCU's floor: there is no 0
      if (muted_) return;
      if (act("m", "1")) {
        preMuteVolume_ = st_.volume >= 1 && st_.volume <= VOLUME_MAX ? st_.volume : volWant_;
        st_.volume = base_.volume = volWant_ = 1;
        muted_ = true;
      }
      break;
    case CmdType::UNMUTE: {                        // only undoes a mute: volume 1 without one is where the fan belongs
      if (!muted_) return;
      int v = preMuteVolume_;
      snprintf(num, sizeof(num), "%d", v);
      if (act("m", num)) { st_.volume = base_.volume = volWant_ = v; muted_ = false; }
      break;
    }
    case CmdType::LOOP:
      if (act(c.param ? "j" : "i")) {
        loopKnown_ = true;
        st_.loopAll = c.param != 0;
        base_.loopAll = c.param != 0;
        if (!c.param) clipKnown_ = false;        // loop one: the next PlayInfo is the clip baseline
      }
      break;
    case CmdType::SWITCHER:
      if (act(c.param ? "a" : "b")) st_.switcher = c.param ? 1 : 0;
      break;
    case CmdType::CATALOG_REFRESH:
      refreshCatalog();
      break;
    case CmdType::BLUETOOTH:
      if (!baseValid_) querySettings();
      if (baseValid_ && base_.ble != (bleWant_ == 1)) switchBle();
      break;
    default:
      return;
  }
  if (playback) nextPoll_ = now + QUICK_POLL_MS;
}

}  // namespace fanlogic
