#include "FanController.h"
#include <stdio.h>
#include <string.h>

namespace fanlogic {

using holofan::CmdType;
using holofan::FanState;

// The get_setting and get_playinfo replies are read into this much, on the
// MCU task's stack. A clip listing is never buffered (0.9.23): it streams.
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
  noteAnswered();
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
  // 0.9.23: the lease talks to the MCU itself (and may list the card): what
  // it may still be printing afterwards is not known here.
  answeredSinceList_ = false;
  listOwed_ = true;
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
  book_.clear();                                 // 0.9.29: the card may have changed: read it until the next whole read
  firstKnown_ = false;                           // 0.9.23: the card's first clip may have changed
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
  SlotFinder f(name);
  bool clean = false;
  if (listing(&SlotFinder::feedThunk, &f, &clean) <= 0) return -1;
  f.finish();
  const bool trusted = trustRead(f.first(), clean);
  if (f.found()) learnPosition(name, trusted ? f.position() : 0);   // a found name is on the card either way
  return f.found() ? 1 : 0;
}

void FanController::noteAnswered() {
  answeredSinceList_ = true;
  answeredRx_ = link_.rxCount();
  listOwed_ = false;
}

int FanController::sendListing(void (*feed)(void* ctx, const char* b, size_t n), void* ctx, uint32_t quietMs,
                               bool* clean) {
  char line[MCU_LINE_MAX];
  if (buildLine("s", nullptr, 0, line, sizeof(line)) < 0) return -1;
  if (clean) *clean = startsClean();
  const uint32_t rx0 = link_.rxCount();
  const int n = link_.transactChunks(line, LIST_TIMEOUT_MS, feed, ctx, quietMs);
  // Review 2026-12 (fourth): rxCount() counts a byte once the link reads it,
  // so what waited in the UART's buffer when startsClean() was asked counts
  // only as transactChunks' drain() drops it: bytes from the MCU since its
  // answer all the same. The read is clean only if all it read went to feed.
  if (clean && link_.rxCount() - rx0 != (uint32_t)(n > 0 ? n : 0)) *clean = false;
  // It ended at quietMs of quiet (or gave up): that may be a pause inside
  // the listing, with the rest still to come.
  answeredSinceList_ = false;
  listOwed_ = true;
  return n;
}

// 0.9.23 (review 2026-12, second): a listing read of ours that ended on its
// quiet window may have ended at a pause, and nothing after it (an answer to
// get_setting or get_playinfo, a settle) showed that the MCU was done. Sent
// at once, the next "s" would reach an MCU about to print the rest. So the
// MCU first gets listingAgain's wait, and, as there (review 2026-12,
// third), no "s" if it is still printing when that wait runs out: the
// listing stays owed. A first read with nothing owed (the fan's PlayInfo
// poll came between) goes at once, as before. #HLFG, #HLFT and #HLFC ask
// get_playinfo before they get here (execute): an answer clears what is
// owed, so this wait is for an MCU that did not answer (review 2026-12,
// fourth).
int FanController::listing(void (*feed)(void* ctx, const char* b, size_t n), void* ctx, bool* clean) {
  if (listOwed_) {
    const uint32_t t0 = timeNow();
    settle(LIST_QUIET_MS, LIST_MAX_MS);
    if (timeNow() - t0 >= LIST_MAX_MS) return -1;
  }
  return sendListing(feed, ctx, CHUNK_QUIET_MS, clean);
}

void FanController::learnFirst(const char* name) {
  strncpy(firstName_, name, sizeof(firstName_) - 1);
  firstName_[sizeof(firstName_) - 1] = '\0';
  firstKnown_ = true;
}

bool FanController::trustRead(const char* first, bool clean) {
  if (clean) {
    // A read without a clip name may have ended before the first clip (a
    // pause): it says nothing of which clip that is.
    if (first[0]) learnFirst(first);
    return true;
  }
  return firstKnown_ && strcmp(first, firstName_) == 0;
}

// An "s" reply may go on after a pause longer than the first read's quiet
// window (350 ms); the first read then ends with the rest of that listing
// still to come. Sent at once, the second "s" would reach an MCU about to
// print it (McuUart's drain() finds nothing during the pause): the rest
// would come first, and a finder restarted for the second read would count
// it from the listing's first place (review 2026-12: #HLFG71 played the
// 41st clip), or the busy MCU would drop the "s". So the MCU first gets
// settleIfCut's wait (quiet for LIST_QUIET_MS, at most LIST_MAX_MS). If it
// is still printing when that runs out, no "s" goes to it. Then the second
// read, which ends at a list start's quiet window (as ListRunner::capture's).
// The wait covers a pause of up to about 1.35 s (the first read's 350 ms
// and its 1 s). After a longer one the second read too begins with the
// rest; trustRead then refuses its places (the callers' second check).
// The wait may itself end at a second pause, after it has read clips of
// that listing (review 2026-12, third): the second read then begins at a
// clip further down. So what the wait reads is looked at too: after a
// first read that ended before the first clip (atStart), the first whole
// clip name it reads is the card's first clip, and the second read counts
// only if it begins with that name.
namespace {
struct WaitRead {
  IndexFinder lead{1};                 // the first clip name the wait reads
  size_t fed = 0;                      // the bytes it was handed
  static void feedThunk(void* ctx, const char* b, size_t n) {
    WaitRead* w = static_cast<WaitRead*>(ctx);
    w->fed += n;
    w->lead.feed(b, n);
  }
};
}  // namespace

int FanController::listingAgain(void (*feed)(void* ctx, const char* b, size_t n), void* ctx, bool atStart,
                                bool* clean) {
  *clean = false;
  WaitRead wait;
  const uint32_t t0 = timeNow();
  const int got = link_.collectChunks(&WaitRead::feedThunk, &wait, LIST_QUIET_MS, LIST_MAX_MS);
  if (timeNow() - t0 >= LIST_MAX_MS) return -1;  // still printing: the first read stays owed
  listOwed_ = false;
  if (atStart) {
    const bool named = wait.lead.found();        // from a whole line: finish() would take a cut one too
    wait.lead.finish();
    if (got <= 0) {
      *clean = true;                             // nothing came: still before the first clip
    } else if (wait.fed == (size_t)got) {        // else it read what it did not hand on: nothing is known
      if (named) learnFirst(wait.lead.name());
      else if (!wait.lead.endedMidLine()) *clean = true;   // no clip name, and it ended at a line end
    }
  }
  // Review 2026-12 (fifth): as sendListing's own check. A pause that ends as
  // the wait gives up leaves the first clips in the UART's buffer, and the
  // read's drain() drops them: then it begins further down.
  const uint32_t rx0 = link_.rxCount();
  const int n = sendListing(feed, ctx, LIST_QUIET_MS, nullptr);
  if (*clean && link_.rxCount() - rx0 != (uint32_t)(n > 0 ? n : 0)) *clean = false;
  return n;
}

void FanController::learnPosition(const char* name, int pos) {
  strncpy(posName_, name ? name : "", sizeof(posName_) - 1);
  posName_[sizeof(posName_) - 1] = '\0';
  posIndex_ = pos;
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
  // 0.9.23 (review 2026-12, third): only a reply that parses answers this
  // line; "PlayInfo" alone may be part of a clip name in a listing the MCU
  // still prints (it dropped the line meanwhile).
  noteAnswered();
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

// 0.9.23: one streamed listing, kept as numbers: the card's clip count,
// #HLFD's line (as many names as fit one mesh command) and the playing
// clip's position. transactChunks reads the listing until 350 ms of quiet
// (on the fan it keeps reading while the MCU is still printing); a pause
// longer than that inside the listing ends the read there (#HLFD documents
// it), and the next listing read of ours waits first (listOwed_).
void FanController::refreshCatalog() {
  holofan::CatalogLine fresh;
  // 0.9.29: the same read fills the names by slot (#HLFT plays from them).
  struct Sinks {
    holofan::CatalogLine* line;
    SlotBook* book;
    static void add(void* ctx, const char* name) {
      Sinks* k = static_cast<Sinks*>(ctx);
      k->line->add(name);
      k->book->add(name);
    }
  } sinks{&fresh, &book_};
  book_.begin();
  IndexFinder f(0, playing_[0] ? playing_ : nullptr, &Sinks::add, &sinks);
  bool clean = false;
  bool answered = false;
  bool atStart = false;
  // 0.9.25: a listing that brings no clip name at all (the MCU was busy) is
  // asked again, LIST_READS reads in all; one with a name is read once. The
  // reads again go as PLAY_INDEX's: listingAgain waits for the quiet and
  // tells whether the read begins at the first clip.
  for (int i = 0; i < LIST_READS; i++) {
    int n;
    if (i == 0) {
      n = listing(&IndexFinder::feedThunk, &f, &clean);
    } else {
      f.restart();
      fresh = holofan::CatalogLine();
      book_.begin();
      n = listingAgain(&IndexFinder::feedThunk, &f, atStart, &clean);
    }
    if (n > 0) {
      answered = true;
      // 0.9.19's drain, kept: after a listing longer than the 1 KB this read
      // used to stop at, the MCU gets LIST_QUIET_MS of quiet before the next
      // line. Timed as listing() times its wait (review 2026-12, fourth): a
      // drain that ran to LIST_MAX_MS ended with the MCU still printing, so
      // the listing stays owed.
      const uint32_t t0 = timeNow();
      if (settleIfCut(link_, n, REPLY_BUF) && timeNow() - t0 < LIST_MAX_MS) listOwed_ = false;
    }
    f.finish();
    if (f.first()[0]) break;
    // Read again only a read that brought nothing, or one that began clean
    // and ended at a line end: it ended before the first clip, so the next
    // read begins there. One that ended inside a line (a pause in the first
    // clip's line) is taken as it is, as 0.9.23 takes it.
    if (n > 0 && (!clean || f.endedMidLine())) break;
    atStart = clean && !f.endedMidLine();
  }
  if (!answered) {
    book_.clear();                     // no names known: #HLFT reads the card
    setErr("timeout");                 // keep the old count and line
    return;
  }
  if (!trustRead(f.first(), clean)) {
    book_.clear();
    // It began with the rest of an earlier listing (#HLFC's get_playinfo got
    // no answer): its count, line and places are not the card's.
    learnPosition(playing_, 0);
    updateIndex();
    setErr("timeout");                 // keep the old count and line
    return;
  }
  dcim_ = fresh;
  book_.commit(true);
  learnPosition(playing_, f.position());
  updateIndex();
  setErr("none");
}

// idx=: the playing clip's position, when a listing read found that clip
// (refresh, #HLFG, #HLFT, the restore); 0 for a clip none has found since
// it started (loop all moving on, a list's change) or one not listed.
void FanController::updateIndex() {
  st_.fileIndex = playing_[0] && strcmp(playing_, posName_) == 0 ? posIndex_ : 0;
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

bool FanController::playName(const char* name) {
  char line[MCU_LINE_MAX];
  const char* args[1] = {name};
  if (buildLine("t", args, 1, line, sizeof(line)) < 0) { setErr("badname"); return false; }
  if (!link_.send(line)) { setErr("txfail"); return false; }
  static const char* const kPlayFile[1] = {"play file"};
  if (link_.expect(nullptr, kPlayFile, 1, PLAY_CONFIRM_MS) >= 0)
    link_.collect(nullptr, 0, PLAY_TAIL_QUIET_MS, ACT_SETTLE_MAX_MS);   // the rest of its line: logged
  else
    link_.collect(nullptr, 0, ACT_SETTLE_QUIET_MS, ACT_SETTLE_MAX_MS);  // as act()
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

void FanController::becomeReady(uint32_t now, bool parsed, bool bleOk) {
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
  refreshPlay();                                 // 0.9.23: first, so the listing finds the clip's position
  // 0.9.23: READY comes right after an answer (begin, recover) and no "s"
  // went out since, so this listing begins at the card's first clip whatever
  // else the MCU said meanwhile: no get_playinfo and no wait before it.
  // Review 2026-12 (fourth): only after an answer that parsed. A READY from
  // "PlayInfo" alone (recover()) may come from a clip name in a listing the
  // MCU still prints: the read is then clean only if the refreshPlay() just
  // above parsed (readPlay notes that itself).
  if (parsed) noteAnswered();
  refreshCatalog();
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
bool FanController::recover(bool& parsed, char* diff, size_t diffSize) {
  parsed = true;
  if (querySettings(diff, diffSize)) return true;
  tries_++;
  if (refreshPlay()) { parsed = lastPlayParsed_; return true; }
  tries_++;
  parsed = false;
  return false;
}

void FanController::begin(uint32_t now) {
  now_ = now;
  link_.wake();
  settle(QUERY_SETTLE_QUIET_MS, QUERY_SETTLE_MAX_MS);   // let it finish the wake bytes first
  for (int i = 0; i < SETTING_TRIES - 1; i++) {
    if (querySettings()) { becomeReady(now, true); return; }
    tries_++;
  }
  bool parsed = false;
  if (recover(parsed)) { becomeReady(now, parsed); return; }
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
    bool parsed = false;
    if (recover(parsed, diff, sizeof(diff))) {
      setErr("none");
      becomeReady(now, parsed, bleOk);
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
  // Review 2026-12 (fourth): #HLFG and #HLFT right after a listing read of
  // ours with no answer since (READY's, #HLFC's, the one at the end of an
  // upload) ask get_playinfo first, rather than only waiting for 1 s of quiet
  // before their "s" (listing()), which made a clip start at least 1 s later
  // than in 0.9.22. An answer that parses shows that the MCU has printed what
  // came before (it answers a line only then: untried on a fan, as for
  // CATALOG_REFRESH below), so no wait. listing() still waits when it gets
  // none. Review 2026-12 (fifth): that answer lifts only the wait, and the
  // read counts as it would after the wait: only if its first clip is the
  // card's first clip known (trustRead). Should the premise fail (an answer
  // during a pause in the listing, the rest printed after it), the rest
  // begins the read; taken as clean, it gave a wrong nth, a wrong idx= and a
  // wrong first clip. A read that begins at the first clip counts all the
  // same, so the answered path is as fast. With no first clip known (after a
  // clip lease whose refresh got no answer, or a READY read that held no
  // whole clip name) there is nothing to check by: #HLFG gives badindex, as
  // after the wait, until a read with nothing owed (after the next PlayInfo
  // poll) starts clean. Asked before the clip-change bookkeeping below, so a
  // clip change nobody asked for that this read shows is still reported.
  // 0.9.29: a slot the last whole read kept plays from its name: no card
  // read, so no get_playinfo before one either.
  char kept[holofan::CLIP_NAME_MAX + 1] = {0};
  int keptPos = 0;
  if (c.type == CmdType::PLAY_SLOT) {
    const char* name = nullptr;
    if (book_.find(c.param, &name, &keptPos)) strncpy(kept, name, sizeof(kept) - 1);
  }
  if (listOwed_ && !kept[0] && ((c.type == CmdType::PLAY_INDEX && c.param >= 1) || c.type == CmdType::PLAY_SLOT)) {
    refreshPlay();
    answeredSinceList_ = false;
  }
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
    case CmdType::PLAY_INDEX: {                    // 0.9.23: the nth name of the full listing, read now
      if (c.param < 1) { setErr("badindex"); return; }
      IndexFinder f(c.param);
      bool clean = false;
      // 0.9.25: a first read that got no answer (a busy MCU drops an "s") is
      // asked again too, from before the first clip when it started clean.
      bool answered = listing(&IndexFinder::feedThunk, &f, &clean) > 0;
      f.finish();
      bool trusted = answered && trustRead(f.first(), clean);
      // Not in this read (an "s" reply may go on after a gap), or the read
      // did not begin at the card's first clip, so its nth is another clip
      // (review 2026-12, second): once more, as PLAY_SLOT. Only a read that
      // begins at the first clip gives the nth.
      if (!f.found() || !trusted) {
        // A first read that started clean, held no clip name and ended at a
        // line end ended before the first clip (atStart): unless the wait
        // before the second read takes clips off the front, the second
        // begins at the first clip, whether the rest of that listing or the
        // next listing comes first in it (listingAgain tells). One that
        // ended inside a line may have ended in the first clip's (review
        // 2026-12, third).
        bool atStart = clean && !f.first()[0] && !f.endedMidLine();
        // 0.9.25: a read that brings no clip name at all is asked again, up
        // to LIST_READS reads in all.
        for (int i = 1; i < LIST_READS; i++) {
          bool fromStart = false;
          f.restart();
          trusted = listingAgain(&IndexFinder::feedThunk, &f, atStart, &fromStart) > 0;
          answered = answered || trusted;
          f.finish();
          trusted = trusted && trustRead(f.first(), fromStart);
          if (f.first()[0]) break;
          atStart = fromStart && !f.endedMidLine();
        }
      }
      if (!f.found() || !trusted) { setErr(answered ? "badindex" : "timeout"); return; }
      learnPosition(f.name(), c.param);
      expectClipUntil_ = timeNow() + EXPECT_CLIP_MS;   // from the "t": the reads before it may take seconds
      // Only "t": the MCU drops a "t" that follows "a" (switcher on) at once.
      playback = playName(f.name());
      break;
    }
    case CmdType::PLAY_SLOT: {                     // the kept names (0.9.29), else the full listing
      if (kept[0]) {
        learnPosition(kept, keptPos);
        expectClipUntil_ = timeNow() + EXPECT_CLIP_MS;
        playback = playName(kept);
        break;
      }
      SlotFinder f(c.param);
      bool clean = false;
      bool answered = listing(&SlotFinder::feedThunk, &f, &clean) > 0;   // as PLAY_INDEX (0.9.25)
      f.finish();
      bool trusted = answered && trustRead(f.first(), clean);
      // 0.9.23: an "s" reply may go on after a gap longer than the first read's
      // quiet window: once the first listing has ended, read it once more with
      // a list start's (LIST_QUIET_MS), from its first line, before giving up
      // (listingAgain; ListRunner::capture reads twice too). Not when the read
      // only did not begin at the card's first clip (review 2026-12, fourth):
      // the clip it found is on the card and plays at once, as up to 0.9.22
      // (#HLFT plays by name); only its place is not the one counted, so idx=
      // shows 0 until a later listing read finds it (#HLFC, the refresh at the
      // end of an upload). That takes a whole line, though: one a line end
      // closed (not endedMidLine) after the read's first clip name, which may
      // be the tail of a longer line (cut by a pause, or by a drain). Anything
      // else is read again, as before.
      const bool whole = f.found() && !f.endedMidLine() && strcmp(f.name(), f.first()) != 0;
      char firstFind[holofan::CLIP_NAME_MAX + 1] = {0};
      if (!f.found() || (!trusted && !whole)) {
        if (f.found()) strncpy(firstFind, f.name(), sizeof(firstFind) - 1);
        bool atStart = clean && !f.first()[0] && !f.endedMidLine();   // as PLAY_INDEX
        for (int i = 1; i < LIST_READS; i++) {     // as PLAY_INDEX (0.9.25)
          bool fromStart = false;
          f.restart();
          trusted = listingAgain(&SlotFinder::feedThunk, &f, atStart, &fromStart) > 0;
          answered = answered || trusted;
          f.finish();
          trusted = trusted && trustRead(f.first(), fromStart);
          if (f.first()[0]) break;
          atStart = fromStart && !f.endedMidLine();
        }
      }
      // A clip found only by reads that did not begin at the first clip still
      // plays (#HLFT matches by name, as up to 0.9.22), its place unknown: idx=0.
      const char* name = f.found() ? f.name() : firstFind;
      if (!name[0]) { setErr(answered ? "noslot" : "timeout"); return; }
      learnPosition(name, f.found() && trusted ? f.position() : 0);
      expectClipUntil_ = timeNow() + EXPECT_CLIP_MS;   // as PLAY_INDEX
      playback = playName(name);                   // "t" only, as PLAY_INDEX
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
      // #HLFC and the return to the mesh after a session whose clip leases
      // changed the card (0.9.28; READY's refresh comes right after an
      // answer): get_playinfo first, unless the MCU has answered since our
      // last "s". It answers only once it has printed any listing before (an
      // upload's, a clip list's, a raw "s"; untried on a fan, docs/
      // HOW_IT_WORKS.md section 3), so the read then begins at the
      // card's first clip, as READY's does, and finds the playing clip's
      // place. Here, not in refreshCatalog: its 1 KB reply then is not on the
      // stack under the refresh's line and finder. Asked twice if need be
      // (review 2026-12, third): an MCU busy right after an upload may miss
      // the first, and a refresh whose read does not begin at the first clip
      // keeps n= and #HLFD's line from before.
      for (int i = 0; i < 2 && !startsClean(); i++) refreshPlay();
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
