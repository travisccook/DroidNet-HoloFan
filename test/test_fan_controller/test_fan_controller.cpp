#include <unity.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <string>
#include <vector>
#include "FanController.h"
#include "ClipOps.h"

using namespace fanlogic;
using holofan::Cmd;
using holofan::CmdType;
using holofan::FanState;
static const char* const BLACK_CLIP_NAME = fanlogic::BLACK_CLIP;

// A scripted MCU: answers get_setting / get_playinfo / s from its fields,
// records every line written (send and transact alike).
class FakeMcu : public McuLink {
 public:
  bool alive = true;
  std::string setting = "setting on all 2 3 164 F-S12\n";
  std::string playinfo = "PlayInfo \"02-Name.bin\" playing 8 24\n";
  std::vector<std::string> listFirst;   // what the next "s" get instead of `list`, one each (MCU busy)
  std::string list = "02-Name.bin\n03-Name.bin\n04-Name.bin\n05-Name.bin\n";
  bool sendOk = true;
  int wakes = 0;
  std::vector<std::string> lines;
  bool applyVolume = true;    // "m <v>" sets the volume field of `setting` (false: the MCU ignores it) ...
  int dropVolume = 0;         // ... except the first dropVolume of them (MCU busy)
  int silentSettings = 0;     // the next silentSettings get_setting go unanswered (MCU busy)
  int silentPlay = 0;         // the next silentPlay get_playinfo go unanswered (MCU busy)
  int silentAfterM = 0;       // after each "m", this many get_setting go unanswered
  bool applyLoop = true;      // "i" / "j" set the loop field of `setting` one / all
  bool applyBle = true;       // "d" / "c" set the ble field of `setting` off / on (false: the MCU ignores them)
  int dropBle = 0;            // ... except the first dropBle of them (MCU busy)

  void wake() override { wakes++; }
  bool send(const char* line) override {
    lines.push_back(line);
    if (strncmp(line, "m ", 2) == 0 && silentAfterM > 0) silentSettings = silentAfterM;
    bool bleLine = strcmp(line, "d\n") == 0 || strcmp(line, "c\n") == 0;
    if (bleLine && dropBle > 0) { dropBle--; bleLine = false; }
    if (applyBle && bleLine && setting.rfind("setting ", 0) == 0) {
      size_t sp = setting.find(' ', 8);
      if (sp != std::string::npos) setting = std::string("setting ") + (line[0] == 'c' ? "on" : "off") + setting.substr(sp);
    }
    if (applyLoop && (strcmp(line, "i\n") == 0 || strcmp(line, "j\n") == 0) && setting.rfind("setting ", 0) == 0) {
      size_t a = setting.find(' ', 8), b = a == std::string::npos ? a : setting.find(' ', a + 1);
      if (b != std::string::npos) setting = setting.substr(0, a + 1) + (line[0] == 'i' ? "one" : "all") + setting.substr(b);
    }
    if (applyVolume && strncmp(line, "m ", 2) == 0) {
      if (dropVolume > 0) dropVolume--;
      else {                                     // "setting <ble> <loop> <brightness> <volume> ..."
        size_t sp = 0;
        for (int i = 0; i < 4 && sp != std::string::npos; i++) sp = setting.find(' ', i ? sp + 1 : 0);
        if (sp != std::string::npos && sp + 1 < setting.size()) setting[sp + 1] = line[2];
      }
    }
    return sendOk;
  }
  bool drainSend(const char* line) override { drain(); return send(line); }   // recorded as send() records it
  // What rxCount() reports: every byte this fake hands back is counted, as
  // McuUart's note() counts every byte it reads, drained ones included. A
  // test adds to it by hand for bytes another reader had from the MCU.
  uint32_t rx = 0;
  uint32_t rxCount() const override { return rx; }
  // Review 2026-12 (fourth): bytes waiting in the UART's buffer, which the
  // next line's drain() drops (counted in rx then, as on McuUart). idle()
  // puts a rest the MCU prints meanwhile here.
  uint32_t drainBytes = 0;
  void drain() { rx += drainBytes; drainBytes = 0; }
  int transact(const char* line, const char* needle, uint32_t timeoutMs, char* reply, size_t size) override {
    drain();
    lines.push_back(line);
    if (!listRest.empty() && restWait > timeoutMs) {   // still paused: no answer in time (the line is lost)
      restWait -= timeoutMs;
      if (size) reply[0] = '\0';
      return 0;
    }
    std::string r = listRest;                        // a cut listing's rest comes first (streamChunks)
    listRest.clear();
    if (alive && !stillPrinting) {                   // an MCU still printing answers nothing in time
      if (strcmp(line, "get_setting\n") == 0) {
        if (silentSettings > 0) silentSettings--;
        else r = setting;
      }
      else if (strcmp(line, "get_playinfo\n") == 0) {
        if (silentPlay > 0) silentPlay--;
        else r = playinfo;
      }
      else if (strcmp(line, "s\n") == 0) {
        r = listFirst.empty() ? list : listFirst.front();
        if (!listFirst.empty()) listFirst.erase(listFirst.begin());
      }
    }
    (void)needle;
    snprintf(reply, size, "%s", r.c_str());
    rx += (uint32_t)strlen(reply);
    return (int)strlen(reply);
  }
  // 0.9.23: with streamChunks the "s" listing comes in 128-byte pieces, as
  // McuUart reads it, however long it is; listGapAt > 0 cuts it there for a
  // read whose quiet window is listGapMs or shorter (the MCU paused
  // mid-listing). The rest is still to come, as on the UART: the MCU prints
  // it after its pause whatever was sent meanwhile, and McuUart's drain()
  // finds nothing while the MCU is paused. So the next read (transactChunks,
  // transact or collect) gets it first; with dropBusyS the MCU, still
  // printing it, drops the next "s". Without streamChunks: McuLink's default
  // (1 KB collected, the rest settled), as before.
  // listGapMs is how long the pause lasts, and the MCU pauses there in every
  // listing. A cut read waited quietMs of it; restWait is what is left. A
  // read-only wait shorter than that ends on its quiet window with the rest
  // still to come (restWait shrinks by it); a longer one reads the rest. A
  // read (transact, transactChunks) that gives up (timeoutMs) before the
  // pause ends gets nothing, and its line is lost to the busy MCU.
  bool streamChunks = false;
  size_t listGapAt = 0;
  uint32_t listGapMs = 0;
  std::string listRest;               // what the MCU still has to print of the last listing
  uint32_t restWait = 0;              // ms of its pause still to run before it comes
  // Review 2026-12 (third): a second pause, once, secondGapAt bytes into the
  // rest, of secondGapMs. A wait or a listing read that receives the rest
  // gets it up to there when secondGapMs outlasts its quiet window; what
  // follows is the rest again, secondGapMs less that window later.
  size_t secondGapAt = 0;
  uint32_t secondGapMs = 0;
  std::string takeRest(uint32_t quietMs) {
    std::string r = listRest;
    listRest.clear();
    if (r.empty()) return r;
    if (secondGapAt > 0 && secondGapAt < r.size() && secondGapMs >= quietMs) {
      listRest = r.substr(secondGapAt);
      r.resize(secondGapAt);
      restWait = secondGapMs - quietMs;
    }
    secondGapAt = 0;
    return r;
  }
  // What a read-only wait of quietMs receives: the rest, if its pause ends
  // inside the wait; nothing while it is quiet for the whole window.
  std::string restIn(uint32_t quietMs) {
    if (listRest.empty()) return "";
    if (restWait < quietMs) return takeRest(quietMs);
    restWait -= quietMs;
    return "";
  }
  // ms pass with nothing sent or read: a rest whose pause ends meanwhile is
  // printed into the UART's buffer, and the next line's drain() drops it.
  void idle(uint32_t ms) {
    if (listRest.empty()) return;
    if (restWait <= ms) {
      drainBytes += (uint32_t)listRest.size();
      listRest.clear();
    } else {
      restWait -= ms;
    }
  }
  bool dropBusyS = false;
  // With a clock (the tests' g_clock): each listing read takes listReadMs of
  // it, and with stillPrinting each read-only settle runs to its cap (an MCU
  // still printing when the wait ends).
  uint32_t* clock = nullptr;
  uint32_t listReadMs = 0;
  bool stillPrinting = false;
  std::vector<uint32_t> chunkQuiet;   // quietMs of each transactChunks, in order
  int transactChunks(const char* line, uint32_t timeoutMs, void (*feed)(void* ctx, const char* b, size_t n), void* ctx,
                     uint32_t quietMs = CHUNK_QUIET_MS) override {
    chunkQuiet.push_back(quietMs);
    if (!streamChunks) return McuLink::transactChunks(line, timeoutMs, feed, ctx, quietMs);
    drain();
    lines.push_back(line);
    const bool busy = !listRest.empty();
    if (busy && restWait > timeoutMs) {              // still paused when this read gives up
      restWait -= timeoutMs;
      if (clock) *clock += listReadMs;
      return 0;
    }
    std::string r = takeRest(quietMs);               // the last listing's rest comes first
    std::string fresh;
    if (alive && strcmp(line, "s\n") == 0 && !(busy && dropBusyS)) fresh = list;
    if (!listRest.empty()) {
      listRest += fresh;                             // a second pause in the rest: the new listing follows it
    } else {
      if (listGapAt > 0 && listGapAt < fresh.size() && quietMs <= listGapMs) {
        listRest = fresh.substr(listGapAt);
        fresh.resize(listGapAt);
        restWait = listGapMs - quietMs;
      }
      r += fresh;
    }
    if (clock) *clock += listReadMs;
    rx += (uint32_t)r.size();
    for (size_t i = 0; i < r.size(); i += 128) feed(ctx, r.data() + i, std::min<size_t>(128, r.size() - i));
    return (int)r.size();
  }
  // 0.9.29: with playToken the MCU says "mculog:play file." to each "t"
  // within the wait (the fan's own plays wait for it).
  bool playToken = false;
  int expect(const char* line, const char* const*, int, uint32_t) override {
    if (line) { drain(); lines.push_back(line); }
    if (playToken && alive && !lines.empty() && lines.back().rfind("t ", 0) == 0) return 0;
    return -1;
  }
  std::vector<size_t> settles;   // lines.size() at each read-only settle (collect with no buffer)
  std::vector<uint32_t> settleQuiet;   // and its quietMs
  int collect(char* buf, size_t, uint32_t quietMs, uint32_t maxMs) override {
    if (!buf) { settles.push_back(lines.size()); settleQuiet.push_back(quietMs); }
    const std::string r = restIn(quietMs);           // the rest, if it comes inside this wait, is read and dropped
    if (clock && stillPrinting && !buf) *clock += maxMs;
    rx += (uint32_t)r.size();
    return (int)r.size();
  }
  // The same wait, handing what it reads on in 128-byte pieces (as McuUart);
  // with plainWait, McuLink's default (collect, nothing handed on).
  bool plainWait = false;
  int collectChunks(void (*feed)(void* ctx, const char* b, size_t n), void* ctx, uint32_t quietMs,
                    uint32_t maxMs) override {
    if (plainWait) return McuLink::collectChunks(feed, ctx, quietMs, maxMs);
    settles.push_back(lines.size());
    settleQuiet.push_back(quietMs);
    const std::string r = restIn(quietMs);
    if (clock && stillPrinting) *clock += maxMs;
    rx += (uint32_t)r.size();
    for (size_t i = 0; i < r.size(); i += 128) feed(ctx, r.data() + i, std::min<size_t>(128, r.size() - i));
    return (int)r.size();
  }
  // quietMs of the settle right after line `i`, 0 if there was none.
  uint32_t settleQuietAfter(size_t i) const {
    for (size_t k = 0; k < settles.size(); k++) if (settles[k] == i + 1) return settleQuiet[k];
    return 0;
  }
  // The longest quietMs of the settles right after line `i`, 0 if none.
  uint32_t longestSettleAfter(size_t i) const {
    uint32_t q = 0;
    for (size_t k = 0; k < settles.size(); k++) if (settles[k] == i + 1) q = std::max(q, settleQuiet[k]);
    return q;
  }
  // The MCU was left to settle right after line `i` (0-based) and before the next one.
  bool settledAfter(size_t i) const {
    for (size_t at : settles) if (at == i + 1) return true;
    return false;
  }
  size_t indexOf(const char* line, int nth = 0) const {
    for (size_t i = 0; i < lines.size(); i++) if (lines[i] == line && nth-- == 0) return i;
    return (size_t)-1;
  }
  int count(const char* line) const {
    int n = 0;
    for (const auto& l : lines) if (l == line) n++;
    return n;
  }
  std::string last() const { return lines.empty() ? "" : lines.back(); }
};

static FakeMcu* mcu;
static FanController* fan;
static uint32_t g_clock = 0;                         // FanController::setClock(testNow)
static uint32_t testNow() { return g_clock; }

void setUp() {
  mcu = new FakeMcu();
  fan = new FanController(*mcu);
}
void tearDown() {
  delete fan;
  delete mcu;
}

static void run(CmdType t, int p = 0, uint32_t now = 1000) { fan->execute(Cmd(t, p), now); }

// Review 2026-12 (second): every "t" sent from line `from` on, joined.
static std::string playsSince(size_t from) {
  std::string out;
  for (size_t i = from; i < mcu->lines.size(); i++)
    if (mcu->lines[i].rfind("t ", 0) == 0) out += mcu->lines[i];
  return out;
}

// idx= once `name` plays: PlayInfo polls from `at` on, one POLL_MS apart
// (time in which a paused MCU goes on printing), until one is answered.
static int idxWhilePlaying(const char* name, uint32_t at) {
  mcu->playinfo = std::string("PlayInfo \"") + name + "\" playing 1 24\n";
  const uint32_t parsed = fan->playParsed();
  for (int i = 0; i < 3 && fan->playParsed() == parsed; i++) {
    if (i) mcu->idle(POLL_MS);
    fan->poll(at + (uint32_t)i * POLL_MS);
  }
  TEST_ASSERT_TRUE_MESSAGE(fan->playParsed() > parsed, "no PlayInfo answered");
  return fan->status().fileIndex;
}

void test_begin_ready_loads_settings_catalog_and_play() {
  mcu->applyVolume = true;
  fan->begin(0);
  const auto& s = fan->status();
  TEST_ASSERT_EQUAL(1, mcu->wakes);
  TEST_ASSERT_EQUAL((int)FanState::READY, (int)s.state);
  TEST_ASSERT_TRUE(fan->mcuAnswered());
  TEST_ASSERT_EQUAL(2, s.brightness);
  TEST_ASSERT_EQUAL(VOLUME_START, s.volume);  // the MCU said 3: set to 1
  TEST_ASSERT_FALSE(s.loopAll);               // the MCU said loop all: set to loop one (0.9.26)
  TEST_ASSERT_EQUAL(4, fan->clipCount());
  TEST_ASSERT_EQUAL_STRING("02-Name.bin", s.fileName);
  TEST_ASSERT_EQUAL(1, s.fileIndex);
  TEST_ASSERT_EQUAL((int)holofan::Play::PLAYING, (int)s.play);
  TEST_ASSERT_EQUAL(8, s.progress);
  TEST_ASSERT_EQUAL(24, s.total);
  TEST_ASSERT_EQUAL(-1, s.switcher);
  TEST_ASSERT_EQUAL_STRING("none", s.err);
}

// A silent MCU must not hang or crash: 21 tries, then NOMCU.
void test_begin_silent_mcu_is_nomcu() {
  mcu->alive = false;
  fan->begin(0);
  TEST_ASSERT_EQUAL((int)FanState::NOMCU, (int)fan->status().state);
  TEST_ASSERT_FALSE(fan->mcuAnswered());
  TEST_ASSERT_EQUAL(SETTING_TRIES, mcu->count("get_setting\n"));
  TEST_ASSERT_EQUAL_STRING("nomcu", fan->status().err);
}

void test_nomcu_drops_actions() {
  mcu->alive = false;
  fan->begin(0);
  size_t before = mcu->lines.size();
  run(CmdType::PAUSE);
  run(CmdType::PLAY_INDEX, 1);
  TEST_ASSERT_EQUAL(before, mcu->lines.size());
  TEST_ASSERT_EQUAL_STRING("nomcu", fan->status().err);
}

// The MCU powers up later than us (or comes back): one retry every 10 s.
void test_nomcu_recovers_on_retry() {
  mcu->alive = false;
  fan->begin(0);
  int tries = mcu->count("get_setting\n");
  fan->poll(NOMCU_RETRY_MS - 1);
  TEST_ASSERT_EQUAL(tries, mcu->count("get_setting\n"));
  fan->poll(NOMCU_RETRY_MS);
  TEST_ASSERT_EQUAL(tries + 1, mcu->count("get_setting\n"));
  mcu->alive = true;
  fan->poll(2 * NOMCU_RETRY_MS);
  TEST_ASSERT_EQUAL((int)FanState::READY, (int)fan->status().state);
  TEST_ASSERT_EQUAL(4, fan->clipCount());
  TEST_ASSERT_EQUAL_STRING("none", fan->status().err);
}

void test_poll_cadence_and_update() {
  fan->begin(0);
  int polls = mcu->count("get_playinfo\n");
  fan->poll(POLL_MS - 1);
  TEST_ASSERT_EQUAL(polls, mcu->count("get_playinfo\n"));
  mcu->playinfo = "PlayInfo \"04-Name.bin\" pause 19 24\n";
  fan->poll(POLL_MS);
  TEST_ASSERT_EQUAL(polls + 1, mcu->count("get_playinfo\n"));
  // 0.9.23: no names are kept, so a clip that started by itself has no
  // position until a listing read finds it (#HLFC here)
  TEST_ASSERT_EQUAL(0, fan->status().fileIndex);
  TEST_ASSERT_EQUAL((int)holofan::Play::IDLE, (int)fan->status().play);
  TEST_ASSERT_EQUAL(19, fan->status().progress);
  run(CmdType::CATALOG_REFRESH);
  TEST_ASSERT_EQUAL(3, fan->status().fileIndex);
}

// 0.9.23: at READY the PlayInfo read comes before the listing, so the
// listing finds the playing clip's position (idx=) at once.
void test_ready_reads_the_clip_before_the_listing() {
  fan->begin(0);
  size_t p = mcu->indexOf("get_playinfo\n"), s = mcu->indexOf("s\n");
  TEST_ASSERT_TRUE(p != (size_t)-1 && s != (size_t)-1);
  TEST_ASSERT_TRUE(p < s);
  TEST_ASSERT_EQUAL(1, fan->status().fileIndex);
  TEST_ASSERT_EQUAL_STRING("none", fan->status().err);
}

// Positions past the old 32-name catalog, from a streamed listing over 1 KB.
static std::string longListing(int names);

void test_idx_past_32_from_a_streamed_listing() {
  mcu->streamChunks = true;
  mcu->list = longListing(80);                       // 1600 bytes
  mcu->playinfo = "PlayInfo \"79-LongClipName.bin\" playing 1 24\n";
  fan->begin(0);
  TEST_ASSERT_EQUAL(80, fan->clipCount());
  TEST_ASSERT_EQUAL(80, fan->status().fileIndex);
}

// A position learned by #HLFT, #HLFG or a refresh holds while that clip plays.
void test_idx_follows_play_slot_and_play_index() {
  fan->begin(0);
  run(CmdType::PLAY_SLOT, 4);
  mcu->playinfo = "PlayInfo \"04-Name.bin\" playing 1 24\n";
  fan->poll(POLL_MS);
  TEST_ASSERT_EQUAL(3, fan->status().fileIndex);
  run(CmdType::PLAY_INDEX, 2, POLL_MS);
  mcu->playinfo = "PlayInfo \"03-Name.bin\" playing 1 24\n";
  fan->poll(2 * POLL_MS);
  TEST_ASSERT_EQUAL(2, fan->status().fileIndex);
  mcu->playinfo = "PlayInfo \"05-Name.bin\" playing 1 24\n";   // loop all moved on by itself
  fan->poll(3 * POLL_MS);
  TEST_ASSERT_EQUAL(0, fan->status().fileIndex);
  mcu->playinfo = "PlayInfo \"03-Name.bin\" playing 1 24\n";   // and back to a clip with a known place
  fan->poll(4 * POLL_MS);
  TEST_ASSERT_EQUAL(2, fan->status().fileIndex);
}


// 0.9.29: #HLFT plays from the names READY's listing read kept: no card
// read before the "t" (each cost ~0.6 s on the droid, 2026-12-16).
void test_play_slot_after_ready_plays_without_reading_the_card() {
  fan->begin(0);
  const size_t before = mcu->lines.size();
  run(CmdType::PLAY_SLOT, 4);
  TEST_ASSERT_EQUAL(before + 1, mcu->lines.size());
  TEST_ASSERT_EQUAL_STRING("t 04-Name.bin\n", mcu->last().c_str());
  TEST_ASSERT_EQUAL_STRING("none", fan->status().err);
  mcu->playinfo = "PlayInfo \"04-Name.bin\" playing 1 24\n";
  fan->poll(POLL_MS);
  TEST_ASSERT_EQUAL(3, fan->status().fileIndex);   // its place, from the same read
}

// A clip lease that changed the card: the names kept are gone, so #HLFT
// reads the card again until the next whole read.
void test_play_slot_after_a_card_change_reads_the_card() {
  fan->begin(0);
  fan->endLease(true);
  const size_t before = mcu->lines.size();
  run(CmdType::PLAY_SLOT, 4);
  bool listed = false;
  for (size_t i = before; i < mcu->lines.size(); i++) listed = listed || mcu->lines[i] == "s\n";
  TEST_ASSERT_TRUE(listed);
  TEST_ASSERT_EQUAL_STRING("t 04-Name.bin\n", mcu->last().c_str());
}

void test_play_slot_unchanged_lease_keeps_the_names() {
  fan->begin(0);
  fan->endLease(false);
  const size_t before = mcu->lines.size();
  run(CmdType::PLAY_SLOT, 5);
  TEST_ASSERT_EQUAL(before + 1, mcu->lines.size());
  TEST_ASSERT_EQUAL_STRING("t 05-Name.bin\n", mcu->last().c_str());
}

// A slot the kept names do not have is looked for on the card, as before.
void test_play_slot_not_kept_reads_the_card() {
  fan->begin(0);
  const size_t before = mcu->lines.size();
  run(CmdType::PLAY_SLOT, 9);
  bool listed = false;
  for (size_t i = before; i < mcu->lines.size(); i++) listed = listed || mcu->lines[i] == "s\n";
  TEST_ASSERT_TRUE(listed);
  TEST_ASSERT_EQUAL_STRING("noslot", fan->status().err);
  TEST_ASSERT_EQUAL_STRING("", playsSince(before).c_str());
}

// 0.9.29: a "t" waits for the MCU's "play file" and goes on at once, so the
// [mcu] line reaches the WCB as the clip starts (the plain settle held it
// ACT_SETTLE_QUIET_MS longer); with no "play file", the plain settle.
void test_a_play_goes_on_once_the_mcu_says_play_file() {
  mcu->playToken = true;
  fan->begin(0);
  run(CmdType::PLAY_SLOT, 4);
  const size_t t = mcu->lines.size() - 1;
  TEST_ASSERT_EQUAL_STRING("t 04-Name.bin\n", mcu->lines[t].c_str());
  TEST_ASSERT_EQUAL(PLAY_TAIL_QUIET_MS, mcu->settleQuietAfter(t));
  mcu->playToken = false;
  run(CmdType::PLAY_SLOT, 5);
  TEST_ASSERT_EQUAL(ACT_SETTLE_QUIET_MS, mcu->settleQuietAfter(mcu->lines.size() - 1));
}

void test_ready_goes_nomcu_after_silent_polls() {
  fan->begin(0);
  mcu->alive = false;
  uint32_t t = 0;
  for (int i = 0; i < POLL_MISSES_NOMCU - 1; i++) { t += POLL_MS; fan->poll(t); }
  TEST_ASSERT_EQUAL((int)FanState::READY, (int)fan->status().state);
  t += POLL_MS;
  fan->poll(t);
  TEST_ASSERT_EQUAL((int)FanState::NOMCU, (int)fan->status().state);
  TEST_ASSERT_EQUAL((int)holofan::Play::UNKNOWN, (int)fan->status().play);
}

// Only "t <name>": on the real fan a "t" sent straight after "a" (switcher on)
// is dropped by the MCU (bench 2026-10-06), so #HLFG does not touch the switcher.
void test_play_index_sends_only_the_name() {
  fan->begin(0);
  size_t before = mcu->lines.size();
  run(CmdType::PLAY_INDEX, 3);
  // 0.9.23: the listing, then "t" alone (right after READY's listing read,
  // get_playinfo first: review 2026-12, fourth)
  TEST_ASSERT_EQUAL(before + 3, mcu->lines.size());
  TEST_ASSERT_EQUAL_STRING("get_playinfo\n", mcu->lines[before].c_str());
  TEST_ASSERT_EQUAL_STRING("s\n", mcu->lines[before + 1].c_str());
  TEST_ASSERT_EQUAL_STRING("t 04-Name.bin\n", mcu->last().c_str());
  TEST_ASSERT_EQUAL(-1, fan->status().switcher);
  TEST_ASSERT_EQUAL_STRING("none", fan->status().err);
}

// 0.9.23: n past the card's clips is badindex after the listing, and no "t";
// n below 1 (never parsed) without one.
void test_play_index_out_of_range() {
  fan->begin(0);
  size_t before = mcu->lines.size();
  run(CmdType::PLAY_INDEX, 0);
  TEST_ASSERT_EQUAL(before, mcu->lines.size());
  TEST_ASSERT_EQUAL_STRING("badindex", fan->status().err);
  run(CmdType::PLAY_SLOT, 3);                        // err=none again
  before = mcu->lines.size();
  run(CmdType::PLAY_INDEX, 5);
  TEST_ASSERT_EQUAL_STRING("badindex", fan->status().err);
  for (size_t i = before; i < mcu->lines.size(); i++)   // listings (and the get_playinfo before them), no "t"
    TEST_ASSERT_TRUE(mcu->lines[i] == "s\n" || mcu->lines[i] == "get_playinfo\n");
}

// #HLFG<n> (0.9.23): the nth name of the card as it is now, read each time
// (no names kept): a card that changed behind the fan's back plays right.
// Review 2026-12 (second): right after a listing of ours, with no answer from
// the MCU since, a read whose first clip is not the one the last clean read
// began with is not trusted (it may begin with the rest of that listing):
// badindex. Review 2026-12 (fourth): #HLFG asks get_playinfo first there.
// Review 2026-12 (fifth): its answer lifts only the wait, and the read is
// still checked against the first clip known, so such a card gives badindex
// after an answer too. After the next PlayInfo poll (nothing owed) the read
// starts clean and plays. On a fan the card changes only in a clip lease
// (or with the power off), and the refresh at the lease's end takes the new
// first clip: #HLFG right after it plays at once.
void test_play_index_reads_the_listing_each_time() {
  fan->begin(0);
  mcu->list = "10-A.bin\n11-B.bin\n12-C.bin\n";
  mcu->silentPlay = 1;
  size_t n = mcu->lines.size();
  run(CmdType::PLAY_INDEX, 2);
  TEST_ASSERT_EQUAL_STRING("", playsSince(n).c_str());
  TEST_ASSERT_EQUAL_STRING("badindex", fan->status().err);
  fan->poll(POLL_MS);
  run(CmdType::PLAY_INDEX, 2, POLL_MS);
  TEST_ASSERT_EQUAL_STRING("t 11-B.bin\n", mcu->last().c_str());
  TEST_ASSERT_EQUAL(4, fan->clipCount());            // the count is the last refresh's
  mcu->list = "20-D.bin\n21-E.bin\n";                // no lease: a fan never sees this
  n = mcu->lines.size();
  run(CmdType::PLAY_INDEX, 2, POLL_MS);
  TEST_ASSERT_EQUAL_STRING("get_playinfo\n", mcu->lines[n].c_str());   // answered
  TEST_ASSERT_EQUAL_STRING("", playsSince(n).c_str());
  TEST_ASSERT_EQUAL_STRING("badindex", fan->status().err);
  fan->beginLease();                                 // an upload
  mcu->list = "30-F.bin\n31-G.bin\n";
  fan->endLease(true);
  run(CmdType::CATALOG_REFRESH, 0, POLL_MS);         // the one queued at the lease's end
  TEST_ASSERT_EQUAL(2, fan->clipCount());
  n = mcu->lines.size();
  run(CmdType::PLAY_INDEX, 2, POLL_MS);              // at once: get_playinfo, answered, then the read
  TEST_ASSERT_EQUAL_STRING("get_playinfo\n", mcu->lines[n].c_str());
  TEST_ASSERT_EQUAL_STRING("t 31-G.bin\n", playsSince(n).c_str());
  TEST_ASSERT_EQUAL_STRING("none", fan->status().err);
}

// Past the old 32-name catalog and past 1 KB of listing.
void test_play_index_past_32_and_past_1kb() {
  mcu->streamChunks = true;
  mcu->list = longListing(80);
  fan->begin(0);
  run(CmdType::PLAY_INDEX, 33);
  TEST_ASSERT_EQUAL_STRING("t 32-LongClipName.bin\n", mcu->last().c_str());
  run(CmdType::PLAY_INDEX, 80);
  TEST_ASSERT_EQUAL_STRING("t 79-LongClipName.bin\n", mcu->last().c_str());
  TEST_ASSERT_EQUAL_STRING("none", fan->status().err);
}

void test_play_index_without_a_listing_is_timeout() {
  fan->begin(0);
  mcu->list = "";
  size_t before = mcu->lines.size();
  run(CmdType::PLAY_INDEX, 1);
  TEST_ASSERT_EQUAL_STRING("timeout", fan->status().err);
  TEST_ASSERT_EQUAL(0, mcu->count("t 02-Name.bin\n"));
  TEST_ASSERT_TRUE(mcu->lines.size() > before);
}

// A playback command makes the next poll come soon, so #HLFS catches up.
void test_playback_schedules_quick_poll() {
  fan->begin(0);
  int polls = mcu->count("get_playinfo\n");
  run(CmdType::NEXT, 0, 1000);
  fan->poll(1000 + QUICK_POLL_MS);
  TEST_ASSERT_EQUAL(polls + 1, mcu->count("get_playinfo\n"));
}

void test_simple_actions_map_to_mcu_letters() {
  fan->begin(0);
  run(CmdType::PAUSE);        TEST_ASSERT_EQUAL_STRING("h\n", mcu->last().c_str());
  run(CmdType::NEXT);         TEST_ASSERT_EQUAL_STRING("f\n", mcu->last().c_str());
  run(CmdType::PREV);         TEST_ASSERT_EQUAL_STRING("e\n", mcu->last().c_str());
  run(CmdType::LOOP, 0);      TEST_ASSERT_EQUAL_STRING("i\n", mcu->last().c_str());
  TEST_ASSERT_FALSE(fan->status().loopAll);
  run(CmdType::LOOP, 1);      TEST_ASSERT_EQUAL_STRING("j\n", mcu->last().c_str());
  TEST_ASSERT_TRUE(fan->status().loopAll);
  run(CmdType::SWITCHER, 0);  TEST_ASSERT_EQUAL_STRING("b\n", mcu->last().c_str());
  TEST_ASSERT_EQUAL(0, fan->status().switcher);
  run(CmdType::SWITCHER, 1);  TEST_ASSERT_EQUAL_STRING("a\n", mcu->last().c_str());
  run(CmdType::BRIGHTNESS, 1); TEST_ASSERT_EQUAL_STRING("k 1\n", mcu->last().c_str());
  TEST_ASSERT_EQUAL(1, fan->status().brightness);
  run(CmdType::VOLUME, 2);    TEST_ASSERT_EQUAL_STRING("m 2\n", mcu->last().c_str());
  TEST_ASSERT_EQUAL(2, fan->status().volume);
}

// Out-of-range values are ignored, even if a caller skips parseCommand.
void test_levels_out_of_range_ignored() {
  fan->begin(0);
  size_t before = mcu->lines.size();
  run(CmdType::BRIGHTNESS, 4);
  run(CmdType::VOLUME, 0);
  TEST_ASSERT_EQUAL(before, mcu->lines.size());
  TEST_ASSERT_EQUAL(2, fan->status().brightness);
}

void test_mute_and_unmute_restore_volume() {
  fan->begin(0);              // volume 3 from get_setting
  run(CmdType::VOLUME, 2);
  run(CmdType::MUTE);         TEST_ASSERT_EQUAL_STRING("m 1\n", mcu->last().c_str());
  TEST_ASSERT_EQUAL(1, fan->status().volume);
  size_t n = mcu->lines.size();
  run(CmdType::MUTE);         // already muted: nothing sent, the saved volume is kept
  TEST_ASSERT_EQUAL(n, mcu->lines.size());
  run(CmdType::UNMUTE);       TEST_ASSERT_EQUAL_STRING("m 2\n", mcu->last().c_str());
  TEST_ASSERT_EQUAL(2, fan->status().volume);
  n = mcu->lines.size();
  run(CmdType::UNMUTE);       // not muted, volume 2: nothing to undo, nothing sent
  TEST_ASSERT_EQUAL(n, mcu->lines.size());
  TEST_ASSERT_EQUAL(2, fan->status().volume);
}

// Volume 1 with no mute of ours is where the fan belongs: UNMUTE leaves it.
void test_unmute_without_a_mute_does_nothing() {
  fan->begin(0);
  size_t n = mcu->lines.size();
  run(CmdType::UNMUTE);
  TEST_ASSERT_EQUAL(n, mcu->lines.size());
  TEST_ASSERT_EQUAL(1, fan->status().volume);
}

// There is no cap: every volume 1-3 goes to the MCU as asked.
void test_volume_3_is_sent() {
  fan->begin(0);
  run(CmdType::VOLUME, 1);
  run(CmdType::VOLUME, 3);
  TEST_ASSERT_EQUAL_STRING("m 3\n", mcu->last().c_str());
  TEST_ASSERT_EQUAL(3, fan->status().volume);
}

// 0.9.24: the MCU powers up at volume 3; the fan sets 1 at every connect,
// before anything else, and the boot record keeps what the MCU said.
void test_connect_sets_volume_1() {
  fan->begin(0);                                   // get_setting says volume 3
  TEST_ASSERT_EQUAL(1, mcu->count("m 1\n"));
  TEST_ASSERT_TRUE(mcu->indexOf("m 1\n") < mcu->indexOf("s\n"));
  TEST_ASSERT_EQUAL_STRING("setting on one 2 1 164 F-S12\n", mcu->setting.c_str());
  TEST_ASSERT_EQUAL(1, fan->status().volume);
  TEST_ASSERT_EQUAL(3, fan->bootVolume());
  char out[160];
  TEST_ASSERT_TRUE(fan->formatBoot(out, sizeof(out)) > 0);
  TEST_ASSERT_EQUAL_STRING("[fan] MCU at connect: ble on, loop all, br 2, vol 3, angle 164; playing 02-Name.bin 8/24", out);
  fan->poll(SETTINGS_POLL_MS);                     // our own change: not reported, not sent again
  TEST_ASSERT_EQUAL(1, mcu->count("m 1\n"));
  TEST_ASSERT_FALSE(fan->takeUnprompted(out, sizeof(out)));
}

void test_connect_at_volume_1_sends_nothing() {
  mcu->setting = "setting on all 2 1 164 F-S12\n";
  fan->begin(0);
  TEST_ASSERT_EQUAL(0, mcu->count("m 1\n"));
}

void test_connect_sends_a_dropped_volume_again() {
  mcu->dropVolume = 1;
  fan->begin(0);
  TEST_ASSERT_EQUAL(2, mcu->count("m 1\n"));
  TEST_ASSERT_EQUAL(1, fan->status().volume);
}

// No read-back: the volume stays due and is settled by the next settings read.
void test_connect_volume_without_a_read_back_is_checked_later() {
  mcu->dropVolume = 1;
  mcu->silentAfterM = VOLUME_READS;
  fan->begin(0);
  TEST_ASSERT_EQUAL(0, fan->status().volume);
  mcu->silentAfterM = 0;
  fan->poll(SETTINGS_POLL_MS);
  TEST_ASSERT_EQUAL(1, fan->status().volume);
  TEST_ASSERT_EQUAL_STRING("setting on one 2 1 164 F-S12\n", mcu->setting.c_str());
}

void test_a_volume_the_mcu_refuses_is_reported_once() {
  mcu->applyVolume = false;
  fan->begin(0);
  char out[UNPROMPTED_MAX];
  TEST_ASSERT_TRUE(fan->takeUnprompted(out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("volume did not go to 1 (MCU reports 3)", out);
  int sent = mcu->count("m 1\n");
  fan->poll(SETTINGS_POLL_MS);
  TEST_ASSERT_EQUAL(sent, mcu->count("m 1\n"));
  TEST_ASSERT_FALSE(fan->takeUnprompted(out, sizeof(out)));
}

void test_reconnect_after_nomcu_sets_the_wanted_volume() {
  mcu->alive = false;
  fan->begin(0);
  mcu->alive = true;
  fan->poll(NOMCU_RETRY_MS);
  TEST_ASSERT_EQUAL((int)FanState::READY, (int)fan->status().state);
  TEST_ASSERT_EQUAL(1, fan->status().volume);
}

// A volume asked for is what later connects set: until the next power-up.
void test_a_commanded_volume_is_the_wanted_one() {
  fan->begin(0);
  run(CmdType::VOLUME, 2);
  TEST_ASSERT_EQUAL(2, fan->wantedVolume());
  run(CmdType::MUTE);
  TEST_ASSERT_EQUAL(1, fan->wantedVolume());
  run(CmdType::UNMUTE);
  TEST_ASSERT_EQUAL(2, fan->wantedVolume());
}

// The MCU restarted by itself (Bluetooth on again and volume 3): set 1 again,
// and loop one again (0.9.26).
void test_an_mcu_restart_sets_volume_1_again() {
  fan->wantBluetooth(false);
  fan->begin(0);
  mcu->setting = "setting on all 2 3 164 F-S12\n";
  fan->poll(SETTINGS_POLL_MS);
  TEST_ASSERT_EQUAL(2, mcu->count("i\n"));
  TEST_ASSERT_EQUAL_STRING("setting off one 2 1 164 F-S12\n", mcu->setting.c_str());
  TEST_ASSERT_EQUAL(1, fan->status().volume);
}

// While a clip list plays (no POLL_BLE) the volume waits, and goes after it.
void test_the_volume_waits_out_a_clip_list() {
  mcu->alive = false;
  fan->begin(0);
  mcu->alive = true;
  fan->poll(NOMCU_RETRY_MS, POLL_SETTINGS | POLL_PLAYINFO);
  TEST_ASSERT_EQUAL(0, mcu->count("m 1\n"));
  fan->poll(NOMCU_RETRY_MS + POLL_MS, POLL_ALL);
  TEST_ASSERT_EQUAL(1, mcu->count("m 1\n"));
  TEST_ASSERT_EQUAL(1, fan->status().volume);
}

// A command before the volume could be set wins over it.
void test_a_command_wins_over_a_volume_still_due() {
  mcu->setting = "";
  fan->begin(0);
  run(CmdType::VOLUME, 2);
  mcu->setting = "setting on all 2 2 164 F-S12\n";
  fan->poll(SETTINGS_RETRY_MS);
  TEST_ASSERT_EQUAL(0, mcu->count("m 1\n"));
  TEST_ASSERT_EQUAL(2, fan->status().volume);
}

// READY through PlayInfo alone (get_setting silent, e.g. after the ESP reset
// under a playing MCU): the volume is unknown, so get_setting is retried every
// SETTINGS_RETRY_MS while READY until it answers; then the volume is set.
void test_unknown_volume_is_read_and_set_later() {
  mcu->setting = "";
  fan->begin(0);
  TEST_ASSERT_EQUAL(0, fan->status().volume);
  mcu->setting = "setting on all 2 3 164 F-S12\n";
  for (uint32_t t = POLL_MS; t < SETTINGS_RETRY_MS; t += POLL_MS) fan->poll(t);   // the 3 s poll cadence
  TEST_ASSERT_EQUAL(0, fan->status().volume);
  fan->poll(SETTINGS_RETRY_MS);
  TEST_ASSERT_EQUAL(1, fan->status().volume);
  TEST_ASSERT_EQUAL(1, mcu->count("m 1\n"));
}

// After an upload whose start found the volume unknown: the wanted one.
void test_a_lease_with_no_known_volume_restores_the_wanted_one() {
  mcu->setting = "";
  fan->begin(0);
  fan->beginLease();
  fan->endLease(true);
  mcu->setting = "setting on all 2 3 164 F-S12\n";
  fan->poll(POLL_MS);
  TEST_ASSERT_EQUAL(1, fan->status().volume);
}

// 0.9.8: the settings are read every SETTINGS_POLL_MS while READY, so changes
// we did not command (an MCU re-init, the IR remote, the phone app) are
// reported within that time.
void test_settings_are_read_every_period() {
  mcu->setting = "setting on all 2 2 164 F-S12\n";
  fan->begin(0);
  int reads = mcu->count("get_setting\n");
  for (uint32_t t = POLL_MS; t < SETTINGS_POLL_MS; t += POLL_MS) fan->poll(t);
  TEST_ASSERT_EQUAL(reads, mcu->count("get_setting\n"));
  fan->poll(SETTINGS_POLL_MS);
  TEST_ASSERT_EQUAL(reads + 1, mcu->count("get_setting\n"));
  char out[120];
  TEST_ASSERT_FALSE(fan->takeUnprompted(out, sizeof(out)));   // nothing changed
  TEST_ASSERT_EQUAL(0, (int)fan->unprompted());
}

void test_periodic_read_reports_a_hidden_volume_change() {
  mcu->setting = "setting on all 2 2 164 F-S12\n";
  mcu->applyVolume = true;
  fan->begin(0);
  mcu->setting = "setting on one 2 3 164 F-S12\n";        // the MCU went to 3 by itself
  size_t n = mcu->lines.size();
  fan->poll(SETTINGS_POLL_MS);
  for (size_t i = n; i < mcu->lines.size(); i++) TEST_ASSERT_FALSE(mcu->lines[i].rfind("m ", 0) == 0);
  TEST_ASSERT_EQUAL(3, fan->status().volume);
  char out[120];
  TEST_ASSERT_TRUE(fan->takeUnprompted(out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("vol 1->3", out);
  TEST_ASSERT_EQUAL(1, (int)fan->unprompted());
  TEST_ASSERT_FALSE(fan->takeUnprompted(out, sizeof(out)));   // taken once
}

void test_unprompted_loop_ble_brightness_angle_changes_are_reported() {
  mcu->setting = "setting on one 2 2 164 F-S12\n";
  fan->begin(0);
  mcu->setting = "setting off all 3 1 160 F-S12\n";
  fan->poll(SETTINGS_POLL_MS);
  char out[120];
  TEST_ASSERT_TRUE(fan->takeUnprompted(out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("ble on->off loop one->all br 2->3 angle 164->160", out);
}

// Our own commands move the baseline: no report.
void test_commanded_changes_are_not_reported() {
  mcu->setting = "setting on all 2 2 164 F-S12\n";
  mcu->applyVolume = true;
  fan->begin(0);
  run(CmdType::VOLUME, 1);
  run(CmdType::LOOP, 0);
  mcu->setting = "setting on one 2 1 164 F-S12\n";
  fan->poll(SETTINGS_POLL_MS);
  char out[120];
  TEST_ASSERT_FALSE(fan->takeUnprompted(out, sizeof(out)));
}

// A raw #HLFX line may change anything: the next read sets a new baseline.
void test_raw_lines_rebaseline_silently() {
  mcu->setting = "setting on all 2 2 164 F-S12\n";
  fan->begin(0);
  fan->forgetBaseline();
  mcu->setting = "setting off one 1 1 100 F-S12\n";
  fan->poll(SETTINGS_POLL_MS);
  char out[120];
  TEST_ASSERT_FALSE(fan->takeUnprompted(out, sizeof(out)));
  mcu->setting = "setting off one 1 2 100 F-S12\n";      // a later change is reported again
  fan->poll(2 * SETTINGS_POLL_MS);
  TEST_ASSERT_TRUE(fan->takeUnprompted(out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("vol 1->2", out);
}

// After a clip lease (upload, delete, format) the MCU may have re-initialised:
// read the settings at the next poll instead of up to 30 s later.
void test_settings_checked_soon_after_a_lease() {
  mcu->setting = "setting on one 2 2 164 F-S12\n";
  mcu->applyVolume = true;
  fan->begin(0);
  int reads = mcu->count("get_setting\n");
  fan->checkSettingsSoon();
  mcu->setting = "setting on all 2 3 164 F-S12\n";        // re-initialised: loop all, volume 3
  fan->poll(POLL_MS);
  TEST_ASSERT_EQUAL(reads + 1, mcu->count("get_setting\n"));
  char out[120];
  TEST_ASSERT_TRUE(fan->takeUnprompted(out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("loop one->all vol 1->3", out);
}

// In loop one the clip must not change unless we asked.
void test_unprompted_clip_change_in_loop_one() {
  mcu->setting = "setting on one 2 2 164 F-S12\n";
  fan->begin(0);
  mcu->playinfo = "PlayInfo \"03-Name.bin\" playing 1 24\n";
  fan->poll(POLL_MS);
  char out[120];
  TEST_ASSERT_TRUE(fan->takeUnprompted(out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("clip 02-Name.bin->03-Name.bin", out);
}

void test_commanded_clip_change_is_not_reported() {
  mcu->setting = "setting on one 2 2 164 F-S12\n";
  fan->begin(0);
  run(CmdType::NEXT, 0, 1000);
  mcu->playinfo = "PlayInfo \"03-Name.bin\" playing 1 24\n";
  fan->poll(1000 + QUICK_POLL_MS);
  fan->poll(1000 + QUICK_POLL_MS + POLL_MS);
  char out[120];
  TEST_ASSERT_FALSE(fan->takeUnprompted(out, sizeof(out)));
}

void test_loop_all_clip_changes_are_normal() {
  mcu->setting = "setting on all 2 2 164 F-S12\n";
  fan->begin(0);
  run(CmdType::LOOP, 1);                          // loop all, asked for (0.9.26: the fan holds loop one)
  mcu->playinfo = "PlayInfo \"03-Name.bin\" playing 1 24\n";
  fan->poll(POLL_MS);
  char out[120];
  TEST_ASSERT_FALSE(fan->takeUnprompted(out, sizeof(out)));
}

// READY through PlayInfo only: the first settings read has no baseline to
// compare with, so it reports nothing and fills the boot record (late).
void test_late_first_settings_read_fills_the_boot_record() {
  mcu->setting = "";
  fan->begin(0);                                   // READY through PlayInfo only
  mcu->setting = "setting on all 2 3 164 F-S12\n";
  mcu->applyVolume = true;
  fan->poll(SETTINGS_POLL_MS);
  char out[120];
  TEST_ASSERT_FALSE(fan->takeUnprompted(out, sizeof(out)));
  TEST_ASSERT_EQUAL(3, fan->bootVolume());
  TEST_ASSERT_TRUE(fan->takeBootLate());
  TEST_ASSERT_FALSE(fan->takeBootLate());
}

// Switching to loop one starts a fresh clip baseline (the MCU may have moved
// on between our last poll and the 'i').
void test_loop_one_starts_a_fresh_clip_baseline() {
  mcu->setting = "setting on all 2 2 164 F-S12\n";
  fan->begin(0);
  mcu->playinfo = "PlayInfo \"03-Name.bin\" playing 1 24\n";   // moved on in loop all
  run(CmdType::LOOP, 0);
  fan->poll(POLL_MS);
  char out[120];
  TEST_ASSERT_FALSE(fan->takeUnprompted(out, sizeof(out)));
}

// A raw action re-baselines and reads the settings at the next poll.
void test_forget_baseline_reads_settings_soon() {
  mcu->setting = "setting on one 2 2 164 F-S12\n";
  fan->begin(0);
  int reads = mcu->count("get_setting\n");
  fan->forgetBaseline();
  fan->poll(POLL_MS);
  TEST_ASSERT_EQUAL(reads + 1, mcu->count("get_setting\n"));
}

// Mute follows what the MCU reports: after an outside change away from 1, a
// later #HLFM mutes again.
void test_mute_state_follows_the_mcu() {
  mcu->setting = "setting on all 2 2 164 F-S12\n";
  fan->begin(0);
  run(CmdType::MUTE);
  mcu->setting = "setting on all 2 2 164 F-S12\n";        // someone set 2 again
  fan->poll(SETTINGS_POLL_MS);
  int mutes = mcu->count("m 1\n");
  run(CmdType::MUTE);
  TEST_ASSERT_EQUAL(mutes + 1, mcu->count("m 1\n"));
}

// The check after a clip lease keeps trying for a few polls if the MCU is silent.
void test_post_lease_check_retries() {
  mcu->setting = "setting on one 2 1 164 F-S12\n";
  fan->begin(0);
  fan->checkSettingsSoon();
  mcu->silentSettings = 1;                          // the first post-lease read is lost
  mcu->setting = "setting on all 2 1 164 F-S12\n";
  fan->poll(POLL_MS);
  char out[120];
  TEST_ASSERT_FALSE(fan->takeUnprompted(out, sizeof(out)));
  fan->poll(2 * POLL_MS);                           // tried again: the change is seen
  TEST_ASSERT_TRUE(fan->takeUnprompted(out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("loop one->all", out);
}

// 0.9.8: after a clip lease (upload/delete/format) put back what the MCU
// changed by itself: volume, loop mode, brightness, and the clip that was
// playing (an upload pauses it; the MCU may also re-initialise).
static size_t after(const FakeMcu* m, size_t from, const char* line) {
  for (size_t i = from; i < m->lines.size(); i++) if (m->lines[i] == line) return i;
  return (size_t)-1;
}

void test_restore_after_lease_puts_back_the_state() {
  mcu->setting = "setting on one 2 1 164 F-S12\n";        // loop one, volume 1, playing 02-Name.bin
  fan->begin(0);
  fan->beginLease();
  size_t mark = mcu->lines.size();
  mcu->setting = "setting on all 3 3 164 F-S12\n";        // re-initialised: loop all, br 3, volume 3
  mcu->playinfo = "PlayInfo \"04-Name.bin\" playing 1 24\n";
  fan->endLease(true);
  fan->poll(POLL_MS);
  size_t m1 = after(mcu, mark, "m 1\n"), i = after(mcu, mark, "i\n"), k = after(mcu, mark, "k 2\n"),
         t = after(mcu, mark, "t 02-Name.bin\n");
  TEST_ASSERT_TRUE(m1 != (size_t)-1);
  TEST_ASSERT_TRUE(i != (size_t)-1);
  TEST_ASSERT_TRUE(k != (size_t)-1);
  TEST_ASSERT_TRUE(t != (size_t)-1);
  char out[120];
  TEST_ASSERT_TRUE(fan->takeLeaseReport(out, sizeof(out)));
  TEST_ASSERT_NOT_NULL(strstr(out, "loop one->all"));
  TEST_ASSERT_NOT_NULL(strstr(out, "restored"));
  TEST_ASSERT_FALSE(fan->takeUnprompted(out, sizeof(out)));
  TEST_ASSERT_EQUAL(0, (int)fan->unprompted());          // lease changes are not "unprompted" (chg=)
  TEST_ASSERT_EQUAL(1, (int)fan->leaseChanges());
}

// The upload only paused the clip: it is started again, nothing else is sent.
void test_restore_after_lease_resumes_the_paused_clip() {
  mcu->setting = "setting on one 2 2 164 F-S12\n";
  fan->begin(0);
  fan->beginLease();
  size_t mark = mcu->lines.size();
  mcu->playinfo = "PlayInfo \"02-Name.bin\" pause 8 24\n";
  fan->endLease(true);
  fan->poll(POLL_MS);
  TEST_ASSERT_TRUE(after(mcu, mark, "t 02-Name.bin\n") != (size_t)-1);
  TEST_ASSERT_EQUAL((size_t)-1, after(mcu, mark, "m 2\n"));
  TEST_ASSERT_EQUAL((size_t)-1, after(mcu, mark, "i\n"));
}

// Paused before the lease: stays paused; nothing changed: nothing is sent.
void test_restore_after_lease_leaves_a_paused_fan_paused() {
  mcu->setting = "setting on one 2 2 164 F-S12\n";
  mcu->playinfo = "PlayInfo \"02-Name.bin\" pause 8 24\n";
  fan->begin(0);
  fan->beginLease();
  size_t mark = mcu->lines.size();
  fan->endLease(true);
  fan->poll(POLL_MS);
  for (size_t i = mark; i < mcu->lines.size(); i++)
    TEST_ASSERT_TRUE(mcu->lines[i] == "get_setting\n" || mcu->lines[i] == "get_playinfo\n" || mcu->lines[i] == "s\n");
}

// A command after the lease wins over the restore of what it set.
void test_restore_after_lease_respects_later_commands() {
  mcu->setting = "setting on one 2 1 164 F-S12\n";
  fan->begin(0);
  fan->beginLease();
  mcu->setting = "setting on all 2 2 164 F-S12\n";
  fan->endLease(true);
  run(CmdType::LOOP, 1, 1000);                      // the droid asked for loop all
  run(CmdType::PLAY_INDEX, 3, 1000);                // and clip 3
  size_t mark = mcu->lines.size();
  fan->poll(POLL_MS);
  TEST_ASSERT_EQUAL((size_t)-1, after(mcu, mark, "i\n"));
  TEST_ASSERT_EQUAL((size_t)-1, after(mcu, mark, "t 02-Name.bin\n"));
  TEST_ASSERT_TRUE(after(mcu, mark, "m 1\n") != (size_t)-1);   // the volume was not commanded: restored
}

// A clip that is gone (deleted, or a format) is not started again.
void test_restore_after_lease_skips_a_missing_clip() {
  mcu->setting = "setting on one 2 2 164 F-S12\n";
  fan->begin(0);
  fan->beginLease();
  mcu->list = "03-Name.bin\n04-Name.bin\n";              // 02-Name.bin deleted
  mcu->playinfo = "PlayInfo \"\" idle 0 0\n";
  fan->endLease(true);
  size_t mark = mcu->lines.size();
  fan->poll(POLL_MS);                               // before the queued CATALOG_REFRESH, as in the firmware
  TEST_ASSERT_EQUAL((size_t)-1, after(mcu, mark, "t 02-Name.bin\n"));
}

// 0.9.23: the restore's own listing read gives the restored clip's position
// on the card as it is after the lease.
void test_restore_learns_the_restored_clip_position() {
  mcu->setting = "setting on one 2 2 164 F-S12\n";
  mcu->playinfo = "PlayInfo \"03-Name.bin\" playing 1 24\n";
  fan->begin(0);
  TEST_ASSERT_EQUAL(2, fan->status().fileIndex);
  fan->beginLease();
  mcu->list = "01-New.bin\n02-Name.bin\n03-Name.bin\n04-Name.bin\n05-Name.bin\n";   // an upload
  mcu->playinfo = "PlayInfo \"05-Name.bin\" playing 1 24\n";
  fan->endLease(true);
  fan->poll(POLL_MS);
  TEST_ASSERT_EQUAL(1, mcu->count("t 03-Name.bin\n"));
  mcu->playinfo = "PlayInfo \"03-Name.bin\" playing 2 24\n";
  fan->poll(2 * POLL_MS);
  TEST_ASSERT_EQUAL(3, fan->status().fileIndex);
}

// Review of 0833ada: a lease that changed nothing (a list, EXISTS, an SPI
// failure: release(false)) arms no restore; in loop all the clip moves on.
void test_read_only_lease_restores_nothing() {
  mcu->setting = "setting on all 2 2 164 F-S12\n";
  fan->begin(0);
  fan->beginLease();
  mcu->playinfo = "PlayInfo \"04-Name.bin\" playing 1 24\n";   // loop all moved on
  fan->endLease(false);
  size_t mark = mcu->lines.size();
  fan->poll(POLL_MS);
  TEST_ASSERT_EQUAL((size_t)-1, after(mcu, mark, "t 02-Name.bin\n"));
}

// Loop all before and after, playing: whatever clip it is on is fine.
void test_loop_all_playing_is_left_alone() {
  mcu->setting = "setting on all 2 2 164 F-S12\n";
  fan->begin(0);
  run(CmdType::LOOP, 1);                          // loop all, asked for (0.9.26: the fan holds loop one)
  fan->beginLease();
  mcu->playinfo = "PlayInfo \"01-Other.bin\" playing 1 24\n";
  fan->endLease(true);
  size_t mark = mcu->lines.size();
  fan->poll(POLL_MS);
  TEST_ASSERT_EQUAL((size_t)-1, after(mcu, mark, "t 02-Name.bin\n"));
}

// A second lease before the first restore ran keeps the first snapshot.
void test_back_to_back_leases_keep_the_first_snapshot() {
  mcu->setting = "setting on one 2 2 164 F-S12\n";
  fan->begin(0);
  fan->beginLease();
  std::string black = std::string("PlayInfo \"") + BLACK_CLIP_NAME + "\" pause 1 40\n";
  mcu->playinfo = black;                           // a dark upload: black clip, paused
  fan->endLease(true);
  mcu->silentSettings = SOON_TRIES - 1;            // the first post-lease reads are lost ...
  fan->poll(POLL_MS);                              // ... but PlayInfo answers (black, paused)
  fan->beginLease();                               // the next lease (e.g. the next upload's list)
  fan->endLease(false);
  size_t mark = mcu->lines.size();
  fan->poll(2 * POLL_MS);
  fan->poll(3 * POLL_MS);
  fan->poll(4 * POLL_MS);
  TEST_ASSERT_TRUE(after(mcu, mark, "t 02-Name.bin\n") != (size_t)-1);
}

// Paused before a dark upload: the right clip is shown again, paused.
void test_paused_before_a_dark_upload_gets_its_clip_back_paused() {
  mcu->setting = "setting on one 2 2 164 F-S12\n";
  mcu->playinfo = "PlayInfo \"02-Name.bin\" pause 8 24\n";
  fan->begin(0);
  fan->beginLease();
  mcu->playinfo = std::string("PlayInfo \"") + BLACK_CLIP_NAME + "\" pause 1 40\n";
  fan->endLease(true);
  size_t mark = mcu->lines.size();
  fan->poll(POLL_MS);
  size_t t = after(mcu, mark, "t 02-Name.bin\n");
  TEST_ASSERT_TRUE(t != (size_t)-1);
  TEST_ASSERT_TRUE(after(mcu, t, "h\n") != (size_t)-1);
}

// An unanswered PlayInfo during the restore retries the clip part later.
void test_clip_restore_retries_without_playinfo() {
  mcu->setting = "setting on one 2 2 164 F-S12\n";
  fan->begin(0);
  fan->beginLease();
  mcu->playinfo = "";                              // the MCU does not answer PlayInfo for now
  fan->endLease(true);
  size_t mark = mcu->lines.size();
  fan->poll(POLL_MS);
  TEST_ASSERT_EQUAL((size_t)-1, after(mcu, mark, "t 02-Name.bin\n"));
  mcu->playinfo = "PlayInfo \"02-Name.bin\" pause 8 24\n";
  fan->poll(2 * POLL_MS);
  TEST_ASSERT_TRUE(after(mcu, mark, "t 02-Name.bin\n") != (size_t)-1);
}

// No settings read since boot: the loop mode is unknown and not "restored".
void test_unknown_loop_mode_is_not_restored() {
  mcu->setting = "";
  fan->begin(0);                                   // READY through PlayInfo alone (loopAll defaults to all)
  fan->beginLease();
  mcu->setting = "setting on one 2 2 164 F-S12\n";
  fan->endLease(true);
  size_t mark = mcu->lines.size();
  fan->poll(POLL_MS);
  TEST_ASSERT_EQUAL((size_t)-1, after(mcu, mark, "j\n"));
}

// A restore that never got its settings read expires.
void test_restore_expires() {
  mcu->setting = "setting on one 2 1 164 F-S12\n";
  fan->begin(0);
  fan->beginLease();
  mcu->setting = "";                               // silent from here ...
  fan->endLease(true);
  for (uint32_t t = POLL_MS; t <= RESTORE_MAX_MS + POLL_MS; t += POLL_MS) fan->poll(t);
  mcu->setting = "setting on one 2 2 164 F-S12\n";   // ... back after the limit
  size_t mark = mcu->lines.size();
  fan->poll(RESTORE_MAX_MS + SETTINGS_POLL_MS + POLL_MS);
  TEST_ASSERT_EQUAL((size_t)-1, after(mcu, mark, "m 1\n"));
}

// #HLFY's own volume and raw lines win over a pending restore.
void test_hlfy_and_raw_lines_override_the_restore() {
  mcu->setting = "setting on one 2 1 164 F-S12\n";
  mcu->applyVolume = true;
  fan->begin(0);
  fan->beginLease();
  fan->endLease(true);
  fan->setVolumeChecked(2);
  size_t mark = mcu->lines.size();
  fan->poll(POLL_MS);
  TEST_ASSERT_EQUAL((size_t)-1, after(mcu, mark, "m 1\n"));
}

// 0.9.9 (Bluetooth is not needed on the mesh): with wantBluetooth(false) the MCU's
// ble setting is switched off at connect and kept off; reported, not silent.
// The firmware's order: begin() with no preference, then the saved choice
// (FanMesh posts BLUETOOTH once after NVS is up).
void test_bluetooth_switched_off_at_connect() {
  mcu->setting = "setting on all 2 1 164 F-S12\n";
  fan->begin(0);
  TEST_ASSERT_EQUAL(0, mcu->count("d\n"));
  run(CmdType::BLUETOOTH, 0);
  TEST_ASSERT_EQUAL(1, mcu->count("d\n"));
  TEST_ASSERT_TRUE(mcu->settledAfter(mcu->indexOf("d\n")));
  TEST_ASSERT_EQUAL_STRING("setting off one 2 1 164 F-S12\n", mcu->setting.c_str());
  char out[160];
  TEST_ASSERT_TRUE(fan->formatBoot(out, sizeof(out)) > 0);
  TEST_ASSERT_NOT_NULL(strstr(out, "ble on"));         // the boot record shows what the MCU said
}

void test_bluetooth_already_off_sends_nothing() {
  fan->wantBluetooth(false);
  mcu->setting = "setting off all 2 2 164 F-S12\n";
  fan->begin(0);
  TEST_ASSERT_EQUAL(0, mcu->count("d\n"));
}

void test_bluetooth_dont_care_by_default() {
  mcu->setting = "setting on all 2 2 164 F-S12\n";
  fan->begin(0);
  fan->poll(SETTINGS_POLL_MS);
  TEST_ASSERT_EQUAL(0, mcu->count("d\n"));
}

void test_bluetooth_turned_back_on_by_the_mcu_is_switched_off_and_reported() {
  fan->wantBluetooth(false);
  mcu->setting = "setting on all 2 1 164 F-S12\n";
  fan->begin(0);
  mcu->setting = "setting on one 2 1 164 F-S12\n";      // on again behind our back (e.g. an MCU re-init)
  fan->poll(SETTINGS_POLL_MS);
  TEST_ASSERT_EQUAL(2, mcu->count("d\n"));
  char out[120];
  TEST_ASSERT_TRUE(fan->takeUnprompted(out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("ble off->on (switched off)", out);
}

void test_bluetooth_command_switches_and_reads_back() {
  fan->wantBluetooth(false);
  mcu->setting = "setting on all 2 1 164 F-S12\n";
  fan->begin(0);
  run(CmdType::BLUETOOTH, 1);
  TEST_ASSERT_EQUAL(1, mcu->count("c\n"));
  TEST_ASSERT_EQUAL_STRING("setting on one 2 1 164 F-S12\n", mcu->setting.c_str());
  fan->poll(SETTINGS_POLL_MS);                          // on is now wanted: left alone
  TEST_ASSERT_EQUAL(1, mcu->count("d\n"));
  run(CmdType::BLUETOOTH, 0);
  TEST_ASSERT_EQUAL(2, mcu->count("d\n"));
}

// Review of 3211124: one dropped "d" is sent again, as a dropped "m" is.
void test_one_dropped_d_still_switches_off() {
  mcu->setting = "setting on all 2 1 164 F-S12\n";
  fan->begin(0);
  mcu->dropBle = 1;
  run(CmdType::BLUETOOTH, 0);
  TEST_ASSERT_EQUAL(2, mcu->count("d\n"));
  TEST_ASSERT_EQUAL_STRING("setting off one 2 1 164 F-S12\n", mcu->setting.c_str());
  char out[120];
  TEST_ASSERT_FALSE(fan->takeUnprompted(out, sizeof(out)));
}

// A "stuck" MCU that later shows the wanted state is watched again.
void test_stuck_bluetooth_rearms_when_it_reads_right() {
  fan->wantBluetooth(false);
  mcu->applyBle = false;
  mcu->setting = "setting on all 2 2 164 F-S12\n";
  fan->begin(0);                                   // stuck: reported once
  char out[120];
  fan->takeUnprompted(out, sizeof(out));
  mcu->setting = "setting off all 2 2 164 F-S12\n";     // it went off after all (late apply)
  fan->poll(SETTINGS_POLL_MS);
  int ds = mcu->count("d\n");
  mcu->applyBle = true;
  mcu->setting = "setting on all 2 2 164 F-S12\n";      // and on again later
  fan->poll(2 * SETTINGS_POLL_MS);
  TEST_ASSERT_EQUAL(ds + 1, mcu->count("d\n"));
}

// An MCU that keeps reporting ble on: one report, no "d" every 30 s.
void test_bluetooth_that_does_not_switch_is_reported_once() {
  fan->wantBluetooth(false);
  mcu->applyBle = false;
  mcu->setting = "setting on all 2 2 164 F-S12\n";
  fan->begin(0);
  int ds = mcu->count("d\n");
  TEST_ASSERT_EQUAL(2, ds);                        // tried twice, as a dropped line would be
  char out[120];
  TEST_ASSERT_TRUE(fan->takeUnprompted(out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("ble did not switch off (MCU reports on)", out);
  fan->poll(SETTINGS_POLL_MS);
  fan->poll(2 * SETTINGS_POLL_MS);
  TEST_ASSERT_EQUAL(ds, mcu->count("d\n"));
  TEST_ASSERT_FALSE(fan->takeUnprompted(out, sizeof(out)));
}

// What the MCU said at connect (0.9.8).
void test_boot_record_keeps_the_settings_at_connect() {
  mcu->setting = "setting on all 2 2 164 F-S12\n";
  fan->begin(0);
  char out[160];
  TEST_ASSERT_TRUE(fan->formatBoot(out, sizeof(out)) > 0);
  TEST_ASSERT_EQUAL_STRING("[fan] MCU at connect: ble on, loop all, br 2, vol 2, angle 164; playing 02-Name.bin 8/24",
                           out);
  TEST_ASSERT_EQUAL(2, fan->bootVolume());
}

void test_boot_record_unknown_without_settings() {
  mcu->setting = "";
  fan->begin(0);
  char out[160];
  TEST_ASSERT_TRUE(fan->formatBoot(out, sizeof(out)) > 0);
  TEST_ASSERT_EQUAL_STRING("[fan] MCU at connect: settings not read; playing 02-Name.bin 8/24", out);
  TEST_ASSERT_EQUAL(0, fan->bootVolume());
}

// The wake bytes and a query that got no answer are followed by a settle
// before the next line (0.9.8; the MCU may still be chewing on them).
void test_settle_after_wake_and_after_a_silent_query() {
  mcu->alive = false;
  fan->begin(0);
  TEST_ASSERT_TRUE(mcu->settles.size() > 0);
  TEST_ASSERT_EQUAL(0, (int)mcu->settles[0]);                 // after wake, before the first get_setting
  TEST_ASSERT_TRUE(mcu->settledAfter(0));                     // after the first unanswered get_setting
}

// #HLFY (bench, 0.9.4): set a volume and read it back, sending once more if
// the MCU dropped the line; returns what the MCU reports.
void test_checked_volume_sets_and_reads_back() {
  mcu->setting = "setting on all 2 2 164 F-S12\n";
  mcu->applyVolume = true;
  fan->begin(0);
  TEST_ASSERT_EQUAL(3, fan->setVolumeChecked(3));
  TEST_ASSERT_EQUAL(1, mcu->count("m 3\n"));
  TEST_ASSERT_EQUAL(3, fan->status().volume);
  TEST_ASSERT_EQUAL_STRING("get_setting\n", mcu->last().c_str());
}

void test_checked_volume_resends_a_dropped_line() {
  mcu->setting = "setting on all 2 2 164 F-S12\n";
  mcu->applyVolume = true;
  fan->begin(0);
  mcu->dropVolume = 1;
  TEST_ASSERT_EQUAL(3, fan->setVolumeChecked(3));
  TEST_ASSERT_EQUAL(2, mcu->count("m 3\n"));
}

void test_checked_volume_reports_what_the_mcu_kept() {
  mcu->setting = "setting on all 2 2 164 F-S12\n";
  mcu->applyVolume = true;
  fan->begin(0);
  mcu->dropVolume = 2;                             // both sends dropped
  TEST_ASSERT_EQUAL(1, fan->setVolumeChecked(3));
  TEST_ASSERT_EQUAL(2, mcu->count("m 3\n"));
  TEST_ASSERT_EQUAL(1, fan->status().volume);
}

void test_checked_volume_silent_mcu_reports_0() {
  mcu->applyVolume = true;
  fan->begin(0);
  mcu->alive = false;                              // get_setting no longer answers
  int reads = mcu->count("get_setting\n");
  TEST_ASSERT_EQUAL(0, fan->setVolumeChecked(3));
  TEST_ASSERT_EQUAL(1, mcu->count("m 3\n"));         // silence is not a dropped "m": no resend
  TEST_ASSERT_EQUAL(reads + VOLUME_READS, mcu->count("get_setting\n"));
  TEST_ASSERT_EQUAL(0, fan->status().volume);       // unknown: poll reads it again
}

// Bench 2026-10-07 (0.9.4): right after "m" the MCU often leaves get_setting
// unanswered for a while. The read is retried before "m" is sent again.
void test_checked_volume_waits_out_a_busy_mcu() {
  mcu->applyVolume = true;
  fan->begin(0);
  int reads = mcu->count("get_setting\n");
  mcu->silentSettings = VOLUME_READS - 1;
  TEST_ASSERT_EQUAL(3, fan->setVolumeChecked(3));
  TEST_ASSERT_EQUAL(1, mcu->count("m 3\n"));
  TEST_ASSERT_EQUAL(reads + VOLUME_READS, mcu->count("get_setting\n"));
}

// NOMCU: the volume is still sent, without a read-back.
void test_checked_volume_nomcu_sends_unread() {
  mcu->alive = false;
  fan->begin(0);
  TEST_ASSERT_EQUAL(0, fan->setVolumeChecked(3));
  TEST_ASSERT_EQUAL(1, mcu->count("m 3\n"));
  TEST_ASSERT_EQUAL_STRING("nomcu", fan->status().err);
}

void test_checked_volume_needs_a_level() {
  mcu->alive = false;
  fan->begin(0);
  size_t n = mcu->lines.size();
  TEST_ASSERT_EQUAL(0, fan->setVolumeChecked(0));
  TEST_ASSERT_EQUAL(0, fan->setVolumeChecked(4));
  TEST_ASSERT_EQUAL(n, mcu->lines.size());
  mcu->alive = true;
  fan->poll(NOMCU_RETRY_MS);
  n = mcu->lines.size();
  TEST_ASSERT_EQUAL(0, fan->setVolumeChecked(0));
  TEST_ASSERT_EQUAL(0, fan->setVolumeChecked(4));
  TEST_ASSERT_EQUAL(n, mcu->lines.size());
}

// While the test holds volume 3, the poll leaves it alone (the volume is
// known), and the restore reads back too.
void test_checked_volume_3_survives_polls_and_restores() {
  mcu->applyVolume = true;
  fan->begin(0);
  fan->setVolumeChecked(3);
  int lowered = mcu->count("m 2\n");
  for (uint32_t t = POLL_MS; t <= 3 * SETTINGS_RETRY_MS; t += POLL_MS) fan->poll(t);
  TEST_ASSERT_EQUAL(lowered, mcu->count("m 2\n"));
  TEST_ASSERT_EQUAL(2, fan->setVolumeChecked(2));
  TEST_ASSERT_EQUAL(2, fan->status().volume);
}

// Bench 2026-10-07 (0.9.6 trace): "m 3" then get_setting 4 ms later; the MCU,
// still busy with "m", lost the 'g' and ran "et_setting" as 'e' (previous
// clip: mculog:prev.). Every action is followed by a settle (as ClipOps does
// after "h" and CT) before the next line goes out.
void test_actions_let_the_mcu_settle() {
  mcu->setting = "setting on all 2 2 164 F-S12\n";
  mcu->applyVolume = true;
  fan->begin(0);
  TEST_ASSERT_EQUAL(3, fan->setVolumeChecked(3));
  TEST_ASSERT_TRUE(mcu->settledAfter(mcu->indexOf("m 3\n")));
  const struct { CmdType t; int p; const char* line; } acts[] = {
    {CmdType::VOLUME, 1, "m 1\n"}, {CmdType::BRIGHTNESS, 3, "k 3\n"}, {CmdType::PAUSE, 0, "h\n"},
    {CmdType::NEXT, 0, "f\n"}, {CmdType::PREV, 0, "e\n"}, {CmdType::LOOP, 1, "j\n"}, {CmdType::SWITCHER, 0, "b\n"},
    {CmdType::PLAY_INDEX, 2, "t 03-Name.bin\n"},
  };
  for (const auto& a : acts) {
    run(a.t, a.p);
    TEST_ASSERT_EQUAL_STRING(a.line, mcu->lines.back().c_str());
    TEST_ASSERT_TRUE(mcu->settledAfter(mcu->lines.size() - 1));
  }
}

// #HLFT<NN> (0.9.3): the clip whose name starts with NN- / NN_ in the MCU's
// full listing, played with "t" only.
void test_play_slot_plays_the_matching_name() {
  fan->begin(0);
  run(CmdType::PLAY_SLOT, 4);
  TEST_ASSERT_EQUAL_STRING("t 04-Name.bin\n", mcu->last().c_str());
  TEST_ASSERT_EQUAL_STRING("none", fan->status().err);
}

// 0.9.23: a slot the first listing does not have is looked for once more
// with a list start's longer quiet window (an "s" reply may go on after a
// gap) before err=noslot.
void test_play_slot_missing_is_noslot() {
  fan->begin(0);
  size_t n = mcu->lines.size(), q = mcu->chunkQuiet.size();
  run(CmdType::PLAY_SLOT, 9);
  TEST_ASSERT_EQUAL_STRING("s\n", mcu->last().c_str());   // listed twice, nothing played
  TEST_ASSERT_EQUAL(n + 3, mcu->lines.size());      // get_playinfo first: READY's listing read came last
  TEST_ASSERT_EQUAL_STRING("get_playinfo\n", mcu->lines[n].c_str());
  TEST_ASSERT_EQUAL_STRING("s\n", mcu->lines[n + 1].c_str());
  TEST_ASSERT_EQUAL_UINT32(LIST_QUIET_MS, mcu->settleQuietAfter(n + 1));   // the first listing ends first
  TEST_ASSERT_EQUAL(q + 2, mcu->chunkQuiet.size());
  TEST_ASSERT_EQUAL_UINT32(CHUNK_QUIET_MS, mcu->chunkQuiet[q]);
  TEST_ASSERT_EQUAL_UINT32(LIST_QUIET_MS, mcu->chunkQuiet[q + 1]);
  TEST_ASSERT_EQUAL_STRING("noslot", fan->status().err);
}

// One read when it finds the slot. When the MCU does not answer at all,
// LIST_READS reads, then timeout (0.9.25: a busy MCU drops an "s"; 0.9.23
// alone read once).
void test_play_slot_reads_again_only_after_a_listing_without_it() {
  fan->begin(0);
  size_t q = mcu->chunkQuiet.size();
  fan->forgetNames();                                // 0.9.29: the card's listing read, as before
  run(CmdType::PLAY_SLOT, 3);
  TEST_ASSERT_EQUAL(q + 1, mcu->chunkQuiet.size());
  TEST_ASSERT_EQUAL_STRING("t 03-Name.bin\n", mcu->last().c_str());
  mcu->list = "";
  q = mcu->chunkQuiet.size();
  run(CmdType::PLAY_SLOT, 3);
  TEST_ASSERT_EQUAL(q + LIST_READS, mcu->chunkQuiet.size());
  TEST_ASSERT_EQUAL_STRING("timeout", fan->status().err);
}

// A listing over 1 KB, streamed through transactChunks, in which the MCU
// pauses 600 ms after the 50th name: longer than a reply's quiet window
// (350 ms), shorter than a list start's (1 s). The first read ends at the
// pause, with the rest of that listing still to come (FakeMcu::listRest):
// sent at once, the second "s" would get that rest first, and a finder that
// counts places would count it from 1 (review 2026-12: #HLFG71 played the
// 41st clip). So the first listing is let finish (a settle of
// LIST_QUIET_MS) before the second "s", and the second read starts at the
// listing's first name. The pause is set after the boot's refresh.
static void pausedListing() {
  mcu->streamChunks = true;
  mcu->list = longListing(80);                       // 80 x 20 = 1600 bytes
  fan->begin(0);
  mcu->listGapAt = 50 * 20;
  mcu->listGapMs = 600;
}

void test_play_slot_after_a_pause_in_a_long_listing() {
  pausedListing();
  size_t n = mcu->lines.size(), q = mcu->chunkQuiet.size();
  fan->forgetNames();                                // 0.9.29: the card's listing read, as before
  run(CmdType::PLAY_SLOT, 70);
  TEST_ASSERT_EQUAL(q + 2, mcu->chunkQuiet.size());
  TEST_ASSERT_EQUAL_UINT32(LIST_QUIET_MS, mcu->chunkQuiet[q + 1]);
  TEST_ASSERT_EQUAL(n + 3, mcu->lines.size());      // s, (the first listing ends) s, t
  TEST_ASSERT_EQUAL_STRING("s\n", mcu->lines[n].c_str());
  TEST_ASSERT_EQUAL_UINT32(LIST_QUIET_MS, mcu->settleQuietAfter(n));
  TEST_ASSERT_EQUAL_STRING("s\n", mcu->lines[n + 1].c_str());
  TEST_ASSERT_EQUAL_STRING("t 70-LongClipName.bin\n", mcu->lines[n + 2].c_str());
  TEST_ASSERT_EQUAL_STRING("none", fan->status().err);
  mcu->playinfo = "PlayInfo \"70-LongClipName.bin\" playing 1 24\n";
  fan->poll(POLL_MS);
  TEST_ASSERT_EQUAL(71, fan->status().fileIndex);   // its place in the whole listing, not in its rest
  q = mcu->chunkQuiet.size();
  run(CmdType::PLAY_SLOT, 40, POLL_MS);              // before the pause: one read
  TEST_ASSERT_EQUAL(q + 1, mcu->chunkQuiet.size());
  TEST_ASSERT_EQUAL_STRING("t 40-LongClipName.bin\n", mcu->last().c_str());
}

// #HLFG reads the listing the same way, and plays the 71st name.
void test_play_index_after_a_pause_in_a_long_listing() {
  pausedListing();
  size_t n = mcu->lines.size(), q = mcu->chunkQuiet.size();
  run(CmdType::PLAY_INDEX, 71);
  TEST_ASSERT_EQUAL(q + 2, mcu->chunkQuiet.size());
  TEST_ASSERT_EQUAL_UINT32(LIST_QUIET_MS, mcu->chunkQuiet[q + 1]);
  TEST_ASSERT_EQUAL_UINT32(LIST_QUIET_MS, mcu->settleQuietAfter(n));
  TEST_ASSERT_EQUAL_STRING("t 70-LongClipName.bin\n", mcu->last().c_str());
  TEST_ASSERT_EQUAL_STRING("none", fan->status().err);
  mcu->playinfo = "PlayInfo \"70-LongClipName.bin\" playing 1 24\n";
  fan->poll(POLL_MS);
  TEST_ASSERT_EQUAL(71, fan->status().fileIndex);
  q = mcu->chunkQuiet.size();
  run(CmdType::PLAY_INDEX, 81, POLL_MS);             // past the card: both reads, then badindex
  TEST_ASSERT_EQUAL(q + 2, mcu->chunkQuiet.size());
  TEST_ASSERT_EQUAL_STRING("badindex", fan->status().err);
  TEST_ASSERT_EQUAL_STRING("s\n", mcu->last().c_str());
}

// An MCU that drops an "s" while it still prints the listing before: the
// wait comes first, so the second "s" finds it idle and is answered.
void test_play_index_after_a_pause_when_a_busy_mcu_drops_s() {
  pausedListing();
  mcu->dropBusyS = true;
  run(CmdType::PLAY_INDEX, 71);
  TEST_ASSERT_EQUAL_STRING("t 70-LongClipName.bin\n", mcu->last().c_str());
  TEST_ASSERT_EQUAL_STRING("none", fan->status().err);
}

// Still printing when that wait runs out (LIST_MAX_MS): no second "s" goes
// to the busy MCU, and nothing plays.
void test_no_second_listing_while_the_mcu_still_prints() {
  pausedListing();
  fan->poll(POLL_MS);                                // answered: nothing owed, the first "s" goes at once
  g_clock = 5000;
  fan->setClock(testNow);
  mcu->clock = &g_clock;
  mcu->stillPrinting = true;
  size_t n = mcu->lines.size();
  run(CmdType::PLAY_INDEX, 71, g_clock);
  TEST_ASSERT_EQUAL(n + 1, mcu->lines.size());      // the one "s"
  TEST_ASSERT_EQUAL_STRING("s\n", mcu->lines[n].c_str());
  TEST_ASSERT_TRUE(mcu->settledAfter(n));
  TEST_ASSERT_EQUAL_STRING("badindex", fan->status().err);
}

// Review 2026-12 (third): the same for the wait before a first read (a
// listing read of ours, READY's here, with no answer since; a short one, so
// nothing settled after it). An MCU still printing when that wait runs out
// gets no "s" at all (err=timeout), and the listing stays owed: the next
// command waits again, and reads once the MCU is done.
void test_no_listing_while_the_mcu_still_prints_an_owed_one() {
  fan->begin(0);
  g_clock = 5000;
  fan->setClock(testNow);
  mcu->clock = &g_clock;
  mcu->stillPrinting = true;
  const int s = mcu->count("s\n");
  size_t n = mcu->lines.size();
  run(CmdType::PLAY_INDEX, 2, g_clock);
  TEST_ASSERT_EQUAL(s, mcu->count("s\n"));          // no "s"
  TEST_ASSERT_EQUAL_STRING("get_playinfo\n", mcu->last().c_str());   // asked first: no answer
  TEST_ASSERT_TRUE(mcu->settledAfter(mcu->lines.size() - 1));
  TEST_ASSERT_EQUAL_STRING("timeout", fan->status().err);
  fan->forgetNames();                                // 0.9.29: the card's listing read, as before
  run(CmdType::PLAY_SLOT, 3, g_clock);
  TEST_ASSERT_EQUAL(s, mcu->count("s\n"));
  TEST_ASSERT_EQUAL_STRING("timeout", fan->status().err);
  mcu->stillPrinting = false;                        // it is done: it answers, and the read goes
  n = mcu->lines.size();
  run(CmdType::PLAY_SLOT, 3, g_clock);
  TEST_ASSERT_EQUAL_STRING("get_playinfo\n", mcu->lines[n].c_str());
  TEST_ASSERT_EQUAL_STRING("s\n", mcu->lines[n + 1].c_str());
  TEST_ASSERT_EQUAL_STRING("t 03-Name.bin\n", playsSince(n).c_str());
}

// Review 2026-12 (fourth): the refresh's drain after a listing over 1 KB
// (settleIfCut) took that listing as done even when it ran to its 3 s cap,
// the MCU still printing; the #HLFG right after #HLFC then sent its "s" at
// once to the busy MCU. Timed as the wait before a listing read is: the
// listing stays owed, and that #HLFG sends no "s" (err=timeout).
void test_no_listing_right_after_a_refresh_whose_drain_ran_out() {
  mcu->streamChunks = true;
  mcu->list = longListing(80);                       // 1600 bytes: the refresh drains after its read
  fan->begin(0);
  g_clock = 5000;
  fan->setClock(testNow);
  mcu->clock = &g_clock;
  mcu->stillPrinting = true;
  run(CmdType::CATALOG_REFRESH, 0, g_clock);
  const int s = mcu->count("s\n");
  run(CmdType::PLAY_INDEX, 2, g_clock);
  TEST_ASSERT_EQUAL(s, mcu->count("s\n"));          // no "s" to the MCU still printing
  TEST_ASSERT_EQUAL_STRING("timeout", fan->status().err);
  mcu->stillPrinting = false;                        // it is done: the next one plays
  size_t n = mcu->lines.size();
  run(CmdType::PLAY_INDEX, 2, g_clock);
  TEST_ASSERT_EQUAL_STRING("t 01-LongClipName.bin\n", playsSince(n).c_str());
  TEST_ASSERT_EQUAL_STRING("none", fan->status().err);
}

// Review 2026-12: a clip change #HLFG or #HLFT asked for may show up until
// EXPECT_CLIP_MS after its "t", not after the command came: the listing
// reads before the "t" can take seconds on a long card, and in loop one the
// change then showed as UNPROMPTED.
void test_slow_listing_reads_do_not_make_an_asked_clip_unprompted() {
  mcu->setting = "setting on one 2 2 164 F-S12\n";
  pausedListing();
  g_clock = 10000;
  fan->setClock(testNow);
  mcu->clock = &g_clock;
  mcu->listReadMs = 3000;                            // each listing read: 3 s
  run(CmdType::PLAY_INDEX, 71, g_clock);             // two reads: the "t" at 16 s
  TEST_ASSERT_EQUAL_STRING("t 70-LongClipName.bin\n", mcu->last().c_str());
  mcu->playinfo = "PlayInfo \"70-LongClipName.bin\" playing 1 24\n";
  g_clock += QUICK_POLL_MS;
  fan->poll(g_clock);
  char out[UNPROMPTED_MAX];
  TEST_ASSERT_FALSE(fan->takeUnprompted(out, sizeof(out)));
  run(CmdType::PLAY_SLOT, 75, g_clock);              // the same for #HLFT
  TEST_ASSERT_EQUAL_STRING("t 75-LongClipName.bin\n", mcu->last().c_str());
  mcu->playinfo = "PlayInfo \"75-LongClipName.bin\" playing 1 24\n";
  g_clock += QUICK_POLL_MS;
  fan->poll(g_clock);
  TEST_ASSERT_FALSE(fan->takeUnprompted(out, sizeof(out)));
  mcu->playinfo = "PlayInfo \"76-LongClipName.bin\" playing 1 24\n";   // one nobody asked for
  g_clock += POLL_MS + EXPECT_CLIP_MS;
  fan->poll(g_clock);
  TEST_ASSERT_TRUE(fan->takeUnprompted(out, sizeof(out)));
}

// Review 2026-12 (second): the MCU pauses in every listing before begin(),
// so READY's own refresh ends at the pause (350 ms of quiet) with the rest of
// the listing still to come, and nothing settles after it (it read under
// 1 KB). The next listing read got that rest first and counted from it:
// #HLFG71 played the 41st clip, #HLFT70 showed idx=21.
static void pausedFromTheStart(uint32_t pauseMs) {
  mcu->streamChunks = true;
  mcu->list = longListing(80);                       // 80 x 20 = 1600 bytes
  mcu->listGapAt = 50 * 20;
  mcu->listGapMs = pauseMs;
  fan->begin(0);
}

void test_play_index_after_ready_refresh_cut_by_a_pause() {
  pausedFromTheStart(600);
  TEST_ASSERT_EQUAL(50, fan->clipCount());           // READY's count ends at the pause (#HLFD says so)
  size_t n = mcu->lines.size();
  run(CmdType::PLAY_INDEX, 71);
  TEST_ASSERT_EQUAL_STRING("t 70-LongClipName.bin\n", playsSince(n).c_str());
  TEST_ASSERT_EQUAL_STRING("none", fan->status().err);
  TEST_ASSERT_EQUAL(71, idxWhilePlaying("70-LongClipName.bin", POLL_MS));
}

void test_play_slot_after_ready_refresh_cut_by_a_pause() {
  pausedFromTheStart(600);
  size_t n = mcu->lines.size();
  run(CmdType::PLAY_SLOT, 70);
  TEST_ASSERT_EQUAL_STRING("t 70-LongClipName.bin\n", playsSince(n).c_str());
  TEST_ASSERT_EQUAL(71, idxWhilePlaying("70-LongClipName.bin", POLL_MS));
}

// #HLFC then #HLFG at once (or a command queued behind the end of an upload's
// refresh): the refresh ends at the pause, the #HLFG comes before any poll.
void test_play_index_right_after_a_catalog_refresh_cut_by_a_pause() {
  pausedListing();
  run(CmdType::CATALOG_REFRESH);
  TEST_ASSERT_EQUAL(50, fan->clipCount());
  size_t n = mcu->lines.size();
  run(CmdType::PLAY_INDEX, 71);
  TEST_ASSERT_EQUAL_STRING("t 70-LongClipName.bin\n", playsSince(n).c_str());
  TEST_ASSERT_EQUAL(71, idxWhilePlaying("70-LongClipName.bin", POLL_MS));
}

// A listing read of ours that ended on its quiet window, with no settle
// after it, may have ended at a pause: unless the MCU has answered
// get_playinfo or get_setting since (it answers only once it has printed
// what came before), the next listing read asks get_playinfo first (review
// 2026-12, fourth; test_ready_then_play_slot_asks_instead_of_waiting), and
// when that gets no answer, it lets the MCU be quiet for LIST_QUIET_MS (at
// most LIST_MAX_MS) before its "s". READY's refresh itself gets no such wait.
void test_a_listing_read_after_one_that_may_have_been_cut_settles_first() {
  fan->begin(0);                                     // a short listing: nothing settles after it
  size_t s = mcu->indexOf("s\n");
  TEST_ASSERT_FALSE(mcu->settledAfter(s - 1));       // READY's refresh: no wait before its "s"
  size_t n = mcu->lines.size();
  mcu->silentPlay = 1;
  run(CmdType::PLAY_INDEX, 2);
  TEST_ASSERT_EQUAL_STRING("get_playinfo\n", mcu->lines[n].c_str());   // no answer
  TEST_ASSERT_EQUAL_STRING("s\n", mcu->lines[n + 1].c_str());
  TEST_ASSERT_EQUAL_UINT32(LIST_QUIET_MS, mcu->longestSettleAfter(n));   // the wait before that "s"
  TEST_ASSERT_EQUAL_STRING("t 03-Name.bin\n", mcu->lines[n + 2].c_str());
  mcu->silentPlay = 2;                               // the same before #HLFC's listing (it asks twice)
  run(CmdType::CATALOG_REFRESH);
  n = mcu->lines.size();
  TEST_ASSERT_EQUAL_STRING("s\n", mcu->lines[n - 1].c_str());
  TEST_ASSERT_EQUAL_STRING("get_playinfo\n", mcu->lines[n - 2].c_str());
  TEST_ASSERT_EQUAL_UINT32(LIST_QUIET_MS, mcu->longestSettleAfter(n - 2));
  mcu->silentPlay = 1;
  fan->forgetNames();                                // 0.9.29: the card's listing read, as before
  run(CmdType::PLAY_SLOT, 4);
  TEST_ASSERT_EQUAL_STRING("get_playinfo\n", mcu->lines[n].c_str());
  TEST_ASSERT_EQUAL_STRING("s\n", mcu->lines[n + 1].c_str());
  TEST_ASSERT_EQUAL_UINT32(LIST_QUIET_MS, mcu->longestSettleAfter(n));
  fan->poll(POLL_MS);                                // PlayInfo answered: nothing of a listing is owed
  n = mcu->lines.size();
  size_t st = mcu->settles.size();
  run(CmdType::PLAY_SLOT, 5, POLL_MS);
  TEST_ASSERT_EQUAL_STRING("s\n", mcu->lines[n].c_str());   // no get_playinfo, no wait
  TEST_ASSERT_EQUAL(st + 1, mcu->settles.size());   // only act()'s, after the "t"
}

// The hit path is unchanged: with nothing of a listing owed, #HLFG and #HLFT
// read the listing once, with 350 ms of quiet as its end, and send "t" with
// no wait before it.
void test_a_clean_listing_is_read_once_with_no_wait() {
  mcu->streamChunks = true;
  mcu->list = longListing(80);
  fan->begin(0);
  fan->poll(POLL_MS);
  size_t n = mcu->lines.size(), q = mcu->chunkQuiet.size(), st = mcu->settles.size();
  run(CmdType::PLAY_INDEX, 71, POLL_MS);
  TEST_ASSERT_EQUAL(n + 2, mcu->lines.size());
  TEST_ASSERT_EQUAL_STRING("s\n", mcu->lines[n].c_str());
  TEST_ASSERT_EQUAL_STRING("t 70-LongClipName.bin\n", mcu->lines[n + 1].c_str());
  TEST_ASSERT_EQUAL(q + 1, mcu->chunkQuiet.size());
  TEST_ASSERT_EQUAL_UINT32(CHUNK_QUIET_MS, mcu->chunkQuiet[q]);
  TEST_ASSERT_EQUAL(st + 1, mcu->settles.size());
  TEST_ASSERT_TRUE(mcu->settledAfter(n + 1));
  TEST_ASSERT_EQUAL(71, idxWhilePlaying("70-LongClipName.bin", 2 * POLL_MS));
  n = mcu->lines.size();
  q = mcu->chunkQuiet.size();
  st = mcu->settles.size();
  fan->forgetNames();                                // 0.9.29: the card's listing read, as before
  run(CmdType::PLAY_SLOT, 75, 2 * POLL_MS);
  TEST_ASSERT_EQUAL(n + 2, mcu->lines.size());
  TEST_ASSERT_EQUAL_STRING("t 75-LongClipName.bin\n", mcu->lines[n + 1].c_str());
  TEST_ASSERT_EQUAL(q + 1, mcu->chunkQuiet.size());
  TEST_ASSERT_EQUAL(st + 1, mcu->settles.size());
  TEST_ASSERT_EQUAL(76, idxWhilePlaying("75-LongClipName.bin", 3 * POLL_MS));
}

static void leftoverFromAnotherReader();

// Review 2026-12 (fourth): right after READY or #HLFC a listing of ours is
// owed, and #HLFT / #HLFG waited for 1 s of quiet before their "s", so show
// control's power-up, READY, #HLFT started its clip at least 1 s later than
// 0.9.22 did. They now ask get_playinfo first: an answer that parses shows
// that the MCU has printed what came before (the premise the refresh's read
// rests on too) and makes the read clean, and the "s" follows at once.
void test_ready_then_play_slot_asks_instead_of_waiting() {
  fan->begin(0);
  size_t n = mcu->lines.size(), st = mcu->settles.size();
  fan->forgetNames();                                // 0.9.29: the card's listing read, as before
  run(CmdType::PLAY_SLOT, 3);
  TEST_ASSERT_EQUAL(n + 3, mcu->lines.size());
  TEST_ASSERT_EQUAL_STRING("get_playinfo\n", mcu->lines[n].c_str());
  TEST_ASSERT_EQUAL_STRING("s\n", mcu->lines[n + 1].c_str());
  TEST_ASSERT_EQUAL_STRING("t 03-Name.bin\n", mcu->lines[n + 2].c_str());
  TEST_ASSERT_EQUAL(st + 1, mcu->settles.size());   // only act()'s, after the "t": no wait
  TEST_ASSERT_TRUE(mcu->settledAfter(n + 2));
  TEST_ASSERT_EQUAL_STRING("none", fan->status().err);
  TEST_ASSERT_EQUAL(2, idxWhilePlaying("03-Name.bin", POLL_MS));
  run(CmdType::CATALOG_REFRESH, 0, POLL_MS);         // #HLFC, then #HLFG at once
  n = mcu->lines.size();
  st = mcu->settles.size();
  run(CmdType::PLAY_INDEX, 4, POLL_MS);
  TEST_ASSERT_EQUAL(n + 3, mcu->lines.size());
  TEST_ASSERT_EQUAL_STRING("get_playinfo\n", mcu->lines[n].c_str());
  TEST_ASSERT_EQUAL_STRING("s\n", mcu->lines[n + 1].c_str());
  TEST_ASSERT_EQUAL_STRING("t 05-Name.bin\n", mcu->lines[n + 2].c_str());
  TEST_ASSERT_EQUAL(st + 1, mcu->settles.size());
  TEST_ASSERT_EQUAL(4, idxWhilePlaying("05-Name.bin", 2 * POLL_MS));
}

// Review 2026-12 (fifth): that answer may also come during a pause inside
// the listing before, with the rest printed after it (the untried premise
// failing): the rest then begins the read. Taken as clean, that read played
// the 55th clip for #HLFG5 and showed idx=21 for #HLFT70, and its first clip
// (the 51st) became the card's, so a later read that began there passed too.
// The answer lifts only the wait: the read is still checked against the
// card's first clip known, and with none known it does not count.
static void assertRightClipOrBadindex(size_t from, const char* want);

class EarlyAnswerMcu : public FakeMcu {
 public:
  int transact(const char* line, const char* needle, uint32_t timeoutMs, char* reply, size_t size) override {
    if (strcmp(line, "get_playinfo\n") != 0 || listRest.empty())
      return FakeMcu::transact(line, needle, timeoutMs, reply, size);
    drain();
    lines.push_back(line);
    snprintf(reply, size, "%s", playinfo.c_str());   // answered in the pause ...
    rx += (uint32_t)strlen(reply);
    restWait = 0;                                    // ... and the rest follows at once
    return (int)strlen(reply);
  }
};

// The tests' mcu and fan, on another fake.
static void useMcu(FakeMcu* m) {
  delete fan;
  delete mcu;
  mcu = m;
  fan = new FanController(*mcu);
}

// READY's listing read ends at a 600 ms pause after the 50th clip (it began
// at the first clip, so that is known); no later listing pauses.
static void earlyAnswerAfterReady() {
  useMcu(new EarlyAnswerMcu());
  mcu->streamChunks = true;
  mcu->list = longListing(80);
  mcu->listGapAt = 50 * 20;
  mcu->listGapMs = 600;
  mcu->playinfo = "PlayInfo \"02-LongClipName.bin\" playing 1 24\n";
  fan->begin(0);
  mcu->listGapAt = 0;
}

void test_an_answer_during_a_pause_never_plays_a_wrong_clip() {
  earlyAnswerAfterReady();
  size_t n = mcu->lines.size();
  run(CmdType::PLAY_INDEX, 5);
  TEST_ASSERT_EQUAL_STRING("get_playinfo\n", mcu->lines[n].c_str());   // asked first: answered
  TEST_ASSERT_EQUAL_STRING("s\n", mcu->lines[n + 1].c_str());          // no wait before the "s"
  TEST_ASSERT_FALSE(mcu->settledAfter(n));
  assertRightClipOrBadindex(n, "t 04-LongClipName.bin\n");
}

void test_an_answer_during_a_pause_never_shows_a_wrong_idx() {
  earlyAnswerAfterReady();
  size_t n = mcu->lines.size();
  run(CmdType::PLAY_SLOT, 70);
  TEST_ASSERT_EQUAL_STRING("get_playinfo\n", mcu->lines[n].c_str());
  TEST_ASSERT_EQUAL_STRING("t 70-LongClipName.bin\n", playsSince(n).c_str());
  const int idx = idxWhilePlaying("70-LongClipName.bin", POLL_MS);
  TEST_ASSERT_TRUE_MESSAGE(idx == 0 || idx == 71, std::to_string(idx).c_str());
  // The read's first clip (the 51st) did not become the card's: a later read
  // that begins there (another reader's rest) is not taken as one that
  // begins at the first clip.
  mcu->listRest = mcu->list.substr(50 * 20);
  mcu->restWait = 0;
  mcu->rx += 1000;
  n = mcu->lines.size();
  run(CmdType::PLAY_INDEX, 2, POLL_MS);
  assertRightClipOrBadindex(n, "t 01-LongClipName.bin\n");
}

// With no first clip known there is nothing to check the read by. Here
// READY's read ends inside the first clip's line (a pause after "DCIM recv
// file list\n0"), so it held no whole clip name, and the MCU answers #HLFG's
// ask in that pause: the read begins with "0-LongClipName.bin", the cut
// line's tail, which reads as a clip name too. Taken as clean, #HLFG1 sent
// "t 0-LongClipName.bin", a clip the card does not have. It gives badindex,
// as after the 1 s wait, and plays once the next PlayInfo poll has left
// nothing owed.
void test_an_answer_during_a_pause_with_no_first_clip_known_plays_no_wrong_clip() {
  useMcu(new EarlyAnswerMcu());
  mcu->streamChunks = true;
  mcu->list = "DCIM recv file list\n" + longListing(80);
  mcu->listGapAt = 21;
  mcu->listGapMs = 600;
  mcu->playinfo = "PlayInfo \"02-LongClipName.bin\" playing 1 24\n";
  fan->begin(0);
  mcu->listGapAt = 0;
  TEST_ASSERT_EQUAL(0, fan->clipCount());            // READY's read held no clip name
  size_t n = mcu->lines.size();
  run(CmdType::PLAY_INDEX, 1);
  TEST_ASSERT_EQUAL_STRING("get_playinfo\n", mcu->lines[n].c_str());
  assertRightClipOrBadindex(n, "t 00-LongClipName.bin\n");
  fan->poll(POLL_MS);
  n = mcu->lines.size();
  run(CmdType::PLAY_INDEX, 1, POLL_MS);
  TEST_ASSERT_EQUAL_STRING("t 00-LongClipName.bin\n", playsSince(n).c_str());
}

// Review 2026-12 (fourth): a clip a first read found plays at once even
// when that read did not begin at the card's first clip: #HLFT plays by
// name, as up to 0.9.22, and only idx= needs the place, which stays 0 until
// a later listing read finds it (#HLFC here). Before, #HLFT read the listing
// a second time first, after 1 s of quiet: at least 2 s more.
void test_play_slot_plays_what_a_read_past_the_first_clip_found_at_once() {
  leftoverFromAnotherReader();
  size_t n = mcu->lines.size(), q = mcu->chunkQuiet.size(), st = mcu->settles.size();
  fan->forgetNames();                                // 0.9.29: the card's listing read, as before
  run(CmdType::PLAY_SLOT, 70, POLL_MS);
  TEST_ASSERT_EQUAL(n + 2, mcu->lines.size());      // s, t
  TEST_ASSERT_EQUAL_STRING("s\n", mcu->lines[n].c_str());
  TEST_ASSERT_EQUAL_STRING("t 70-LongClipName.bin\n", mcu->lines[n + 1].c_str());
  TEST_ASSERT_EQUAL(q + 1, mcu->chunkQuiet.size());
  TEST_ASSERT_EQUAL(st + 1, mcu->settles.size());   // only act()'s, after the "t"
  TEST_ASSERT_EQUAL_STRING("none", fan->status().err);
  TEST_ASSERT_EQUAL(0, idxWhilePlaying("70-LongClipName.bin", 2 * POLL_MS));
  mcu->listGapAt = 0;                                // a listing without the pause
  run(CmdType::CATALOG_REFRESH, 0, 2 * POLL_MS);
  TEST_ASSERT_EQUAL(71, fan->status().fileIndex);
}

// Not when the clip found is that read's first clip name: the read may have
// begun inside a longer line (a pause, a drain), and the clip name be its
// tail. It is read again, as before: here the second read begins at the
// card's first clip and gives the clip's place.
void test_play_slot_reads_again_when_it_found_the_read_first_clip() {
  leftoverFromAnotherReader();                       // the read begins at the 51st clip
  size_t n = mcu->lines.size(), q = mcu->chunkQuiet.size();
  fan->forgetNames();                                // 0.9.29: the card's listing read, as before
  run(CmdType::PLAY_SLOT, 50, POLL_MS);
  TEST_ASSERT_EQUAL_STRING("t 50-LongClipName.bin\n", playsSince(n).c_str());
  TEST_ASSERT_EQUAL(q + 2, mcu->chunkQuiet.size());
  TEST_ASSERT_EQUAL(51, idxWhilePlaying("50-LongClipName.bin", 2 * POLL_MS));
}

// Nor when the clip found is the read's last line and no line end closed it
// (a pause between the name and its newline here): it may be the head of a
// longer line. Read again, as before; the second read gives its place.
void test_play_slot_reads_again_when_it_found_a_last_line_a_pause_cut() {
  leftoverFromAnotherReader();                       // the read begins at the 51st clip ...
  mcu->secondGapAt = 20 * 20 + 19;                   // ... and ends after "70-LongClipName.bin"
  mcu->secondGapMs = 600;
  size_t n = mcu->lines.size(), q = mcu->chunkQuiet.size();
  fan->forgetNames();                                // 0.9.29: the card's listing read, as before
  run(CmdType::PLAY_SLOT, 70, POLL_MS);
  TEST_ASSERT_EQUAL_STRING("t 70-LongClipName.bin\n", playsSince(n).c_str());
  TEST_ASSERT_EQUAL(q + 2, mcu->chunkQuiet.size());   // read twice
  TEST_ASSERT_EQUAL(71, idxWhilePlaying("70-LongClipName.bin", 2 * POLL_MS));
}

// Another reader (a clip list's capture, a raw #HLFX s) left the rest of a
// listing still to come after the fan's last PlayInfo poll. Nothing owed is
// known, so no wait comes first: only the read's first clip name shows that
// it began with that rest.
static void leftoverFromAnotherReader() {
  mcu->streamChunks = true;
  mcu->list = longListing(80);
  fan->begin(0);
  fan->poll(POLL_MS);
  mcu->listGapAt = 50 * 20;
  mcu->listGapMs = 600;
  mcu->listRest = mcu->list.substr(50 * 20);
  mcu->restWait = 250;
  mcu->rx += 1000;                                   // what that reader had from the MCU
}

// #HLFG: a read that does not begin at the listing's first clip is read
// again (as one that lacks the clip), and the second read, which does, counts.
void test_play_index_reads_again_when_a_read_begins_past_the_first_clip() {
  leftoverFromAnotherReader();
  size_t n = mcu->lines.size(), q = mcu->chunkQuiet.size();
  run(CmdType::PLAY_INDEX, 71, POLL_MS);
  TEST_ASSERT_EQUAL_STRING("t 70-LongClipName.bin\n", playsSince(n).c_str());
  TEST_ASSERT_EQUAL_STRING("none", fan->status().err);
  TEST_ASSERT_FALSE(mcu->settledAfter(n - 1));       // no wait before the first read
  TEST_ASSERT_EQUAL(q + 2, mcu->chunkQuiet.size());
  TEST_ASSERT_EQUAL_UINT32(LIST_QUIET_MS, mcu->settleQuietAfter(n));
  TEST_ASSERT_EQUAL(71, idxWhilePlaying("70-LongClipName.bin", 2 * POLL_MS));
}

// Finding 2: a pause of 1.5 s outlasts the 1 s wait before the second read
// too, so both reads begin with the rest of the listing before. #HLFG then
// plays nothing (badindex); #HLFT plays the clip it found by its slot, as
// 0.9.22 did, with idx=0 (its place unknown). After a PlayInfo poll the MCU
// owes nothing and a clip before the pause plays from one read.
void test_play_index_when_both_reads_begin_past_the_first_clip() {
  pausedFromTheStart(1500);
  size_t n = mcu->lines.size();
  run(CmdType::PLAY_INDEX, 71);
  TEST_ASSERT_EQUAL_STRING("", playsSince(n).c_str());
  TEST_ASSERT_EQUAL_STRING("badindex", fan->status().err);
  fan->poll(POLL_MS);
  n = mcu->lines.size();
  run(CmdType::PLAY_INDEX, 40, POLL_MS);
  TEST_ASSERT_EQUAL_STRING("t 39-LongClipName.bin\n", playsSince(n).c_str());
  TEST_ASSERT_EQUAL_STRING("none", fan->status().err);
}

void test_play_slot_when_both_reads_begin_past_the_first_clip() {
  pausedFromTheStart(1500);
  size_t n = mcu->lines.size();
  run(CmdType::PLAY_SLOT, 70);
  TEST_ASSERT_EQUAL_STRING("t 70-LongClipName.bin\n", playsSince(n).c_str());
  TEST_ASSERT_EQUAL_STRING("none", fan->status().err);
  TEST_ASSERT_EQUAL(0, idxWhilePlaying("70-LongClipName.bin", POLL_MS));
}

// A pause longer than LIST_MAX_MS: a read that gives up before it ends gets
// nothing (err=timeout), and the rest comes first in a later read. Whatever
// the order, no clip but the one asked for plays, and idx= is its true
// place or 0.
void test_a_pause_over_3s_never_plays_a_wrong_clip() {
  pausedFromTheStart(4000);
  size_t n = mcu->lines.size();
  for (int i = 0; i < 3; i++) {
    run(CmdType::PLAY_INDEX, 71);
    const std::string err = fan->status().err;
    TEST_ASSERT_TRUE_MESSAGE(err == "badindex" || err == "timeout", err.c_str());
  }
  TEST_ASSERT_EQUAL_STRING("", playsSince(n).c_str());
}

// #HLFT past such a pause: with the MCU pausing there in every listing, the
// clip after it may never be read (noslot); with one pause (READY's listing
// only) it plays. Either way only that clip plays, with idx= its place or 0.
static void playSlot70PastA4sPause(bool everyListing) {
  pausedFromTheStart(4000);
  if (!everyListing) mcu->listGapAt = 0;
  size_t n = mcu->lines.size();
  for (int i = 0; i < 3 && playsSince(n).empty(); i++) {
    run(CmdType::PLAY_SLOT, 70);
    const std::string err = fan->status().err;
    TEST_ASSERT_TRUE_MESSAGE(err == "noslot" || err == "timeout" || err == "none", err.c_str());
  }
  const std::string plays = playsSince(n);
  TEST_ASSERT_TRUE_MESSAGE(plays.empty() || plays == "t 70-LongClipName.bin\n", plays.c_str());
  if (!everyListing) TEST_ASSERT_EQUAL_STRING("t 70-LongClipName.bin\n", plays.c_str());
  if (plays.empty()) return;
  mcu->listGapAt = 0;
  const int idx = idxWhilePlaying("70-LongClipName.bin", POLL_MS);
  TEST_ASSERT_TRUE_MESSAGE(idx == 0 || idx == 71, std::to_string(idx).c_str());
}

void test_a_pause_over_3s_never_shows_a_wrong_idx() {
  playSlot70PastA4sPause(true);
  tearDown();
  setUp();
  playSlot70PastA4sPause(false);
}

// A listing the MCU pauses in before its first clip (opening the card's
// folder, say). A read that started clean but ended there holds no clip
// name: that says nothing of the card's first clip. 0.9.25 reads such a
// listing again at READY (0.9.23 alone left the count at 0): the wait before
// the second read reads the rest of that listing, whose first clip name is
// the card's first clip, which the second read (the next listing, whole)
// begins with, so it counts, and later reads are checked against that name.
void test_a_pause_before_the_first_clip() {
  mcu->streamChunks = true;
  mcu->list = "DCIM recv file list\n" + longListing(80);
  mcu->listGapAt = 20;                               // right after that first line
  mcu->listGapMs = 600;
  fan->begin(0);
  TEST_ASSERT_EQUAL(80, fan->clipCount());           // 0.9.25: read again, all 80
  TEST_ASSERT_EQUAL_STRING("none", fan->status().err);
  fan->poll(POLL_MS);
  size_t n = mcu->lines.size();
  run(CmdType::PLAY_INDEX, 71, POLL_MS);
  TEST_ASSERT_EQUAL_STRING("t 70-LongClipName.bin\n", playsSince(n).c_str());
  TEST_ASSERT_EQUAL_STRING("none", fan->status().err);
  n = mcu->lines.size();
  run(CmdType::PLAY_INDEX, 2, POLL_MS);              // at once: checked against that first clip
  TEST_ASSERT_EQUAL_STRING("t 01-LongClipName.bin\n", playsSince(n).c_str());
  TEST_ASSERT_EQUAL_STRING("none", fan->status().err);
}

// The same pause, 1.5 s long: the wait before the second read (1 s of quiet)
// ends before any of the rest comes, so the rest still begins at the card's
// first clip, and the second read counts from it.
void test_a_long_pause_before_the_first_clip() {
  mcu->streamChunks = true;
  mcu->list = "DCIM recv file list\n" + longListing(80);
  mcu->listGapAt = 20;
  mcu->listGapMs = 1500;
  fan->begin(0);
  mcu->idle(2000);                                   // the rest of READY's listing is printed meanwhile
  fan->poll(POLL_MS);
  size_t n = mcu->lines.size();
  run(CmdType::PLAY_INDEX, 71, POLL_MS);
  TEST_ASSERT_EQUAL_STRING("t 70-LongClipName.bin\n", playsSince(n).c_str());
  TEST_ASSERT_EQUAL_STRING("none", fan->status().err);
  TEST_ASSERT_EQUAL(71, idxWhilePlaying("70-LongClipName.bin", 2 * POLL_MS));
}

// A link whose wait does not hand on what it reads (McuLink's default
// collectChunks): what the wait took off the front is not known, so the
// second read counts only if it begins with a first clip name already
// known. Here none is (READY's read ended before the first clip): badindex.
void test_a_wait_that_hands_nothing_on_learns_nothing() {
  mcu->streamChunks = true;
  mcu->plainWait = true;
  mcu->list = "DCIM recv file list\n" + longListing(80);
  mcu->listGapAt = 20;
  mcu->listGapMs = 600;
  fan->begin(0);
  fan->poll(POLL_MS);
  size_t n = mcu->lines.size();
  run(CmdType::PLAY_INDEX, 71, POLL_MS);
  TEST_ASSERT_EQUAL_STRING("", playsSince(n).c_str());
  TEST_ASSERT_EQUAL_STRING("badindex", fan->status().err);
}

// Review 2026-12 (third). The clip asked for plays (err=none), or nothing
// does (err=badindex): never another clip.
static void assertRightClipOrBadindex(size_t from, const char* want) {
  const std::string plays = playsSince(from), err = fan->status().err;
  TEST_ASSERT_TRUE_MESSAGE((plays == want && err == "none") || (plays.empty() && err == "badindex"),
                           (plays + "|" + err).c_str());
}

// A read ends at 350 ms of quiet wherever that falls, so a pause may cut a
// line. Here a clean first read (the MCU answered get_playinfo first) ends
// inside the first clip's line, and the pause (1.5 s) outlasts the 1 s wait
// before the second read: that read begins with the rest of the cut name.
// The first read held no clip name, but it did not end before the first
// clip, so the second read is not taken to begin at it.
static void answeredThenPausedAt(size_t at, uint32_t ms) {
  mcu->streamChunks = true;
  mcu->list = "DCIM recv file list\n" + longListing(80);   // a 20-byte first line, then 20 bytes a clip
  fan->begin(0);
  fan->poll(POLL_MS);                                // answered: the next listing read starts clean
  mcu->listGapAt = at;
  mcu->listGapMs = ms;
}

void test_play_index_after_a_read_cut_inside_the_first_clip_name() {
  answeredThenPausedAt(20 + 17, 1500);               // "00-LongClipName.b" | "in\n01-..."
  size_t n = mcu->lines.size();
  run(CmdType::PLAY_INDEX, 71, POLL_MS);
  assertRightClipOrBadindex(n, "t 70-LongClipName.bin\n");
}

void test_play_index_after_a_read_cut_where_the_rest_looks_like_a_clip() {
  answeredThenPausedAt(20 + 5, 1500);                // "00-Lo" | "ngClipName.bin\n01-..."
  size_t n = mcu->lines.size();
  run(CmdType::PLAY_INDEX, 1, POLL_MS);
  assertRightClipOrBadindex(n, "t 00-LongClipName.bin\n");
}

void test_play_slot_after_a_read_cut_inside_the_first_clip_name() {
  answeredThenPausedAt(20 + 17, 1500);
  size_t n = mcu->lines.size();
  run(CmdType::PLAY_SLOT, 70, POLL_MS);
  TEST_ASSERT_EQUAL_STRING("t 70-LongClipName.bin\n", playsSince(n).c_str());
  const int idx = idxWhilePlaying("70-LongClipName.bin", 2 * POLL_MS);
  TEST_ASSERT_TRUE_MESSAGE(idx == 0 || idx == 71, std::to_string(idx).c_str());
}

// Two pauses: one before the first clip (600 ms, longer than the first
// read's 350 ms quiet), and one of 1.2 s after the tenth clip. The 1 s wait
// before the second read reads the first ten clips, then ends in the second
// pause; the second read begins at the 11th clip.
static void pausedTwice(size_t secondAt, uint32_t secondMs) {
  answeredThenPausedAt(20, 600);
  mcu->secondGapAt = secondAt;
  mcu->secondGapMs = secondMs;
}

void test_play_index_after_two_pauses() {
  pausedTwice(10 * 20, 1200);
  size_t n = mcu->lines.size();
  run(CmdType::PLAY_INDEX, 71, POLL_MS);
  assertRightClipOrBadindex(n, "t 70-LongClipName.bin\n");
}

void test_play_slot_after_two_pauses() {
  pausedTwice(10 * 20, 1200);
  size_t n = mcu->lines.size();
  run(CmdType::PLAY_SLOT, 70, POLL_MS);
  TEST_ASSERT_EQUAL_STRING("t 70-LongClipName.bin\n", playsSince(n).c_str());
  const int idx = idxWhilePlaying("70-LongClipName.bin", 2 * POLL_MS);
  TEST_ASSERT_TRUE_MESSAGE(idx == 0 || idx == 71, std::to_string(idx).c_str());
}

// The second pause inside the first clip's line ("00-Lo"): the wait reads
// that piece and ends, and the second read begins with "ngClipName.bin".
void test_play_index_when_the_wait_ends_inside_the_first_clip_name() {
  pausedTwice(5, 1200);
  size_t n = mcu->lines.size();
  run(CmdType::PLAY_INDEX, 1, POLL_MS);
  assertRightClipOrBadindex(n, "t 00-LongClipName.bin\n");
}

// Review 2026-12 (fourth): McuUart counts a byte in rxCount() only once it
// reads it, and a listing read's drain() reads (and drops) what waits in the
// UART's buffer after startsClean() was asked. Here another reader's listing
// (a raw "s" that read nothing in its own window) began after the fan's
// PlayInfo poll: its head waits in the buffer and drain() drops it, and its
// rest, from the 41st clip on, comes first in the read. rx had not changed
// before the read, so the read passed as clean: #HLFG2 played the 42nd clip,
// and the 41st became the card's first, so a later read that began there
// passed too. A read whose drain() dropped bytes is not clean.
void test_bytes_drained_before_a_listing_read_make_it_unclean() {
  mcu->streamChunks = true;
  mcu->list = longListing(80);
  fan->begin(0);
  fan->poll(POLL_MS);                                // answered: nothing owed
  mcu->drainBytes = 40 * 20;                         // the other listing's head, in the buffer
  mcu->listRest = mcu->list.substr(40 * 20);         // its rest, after the drain
  mcu->restWait = 0;
  size_t n = mcu->lines.size();
  run(CmdType::PLAY_INDEX, 2, POLL_MS);
  assertRightClipOrBadindex(n, "t 01-LongClipName.bin\n");
  fan->poll(2 * POLL_MS);
  mcu->rx += 7;                                      // an mculog line since: not clean
  mcu->listRest = mcu->list.substr(40 * 20);         // a read that begins at the 41st clip
  mcu->restWait = 0;
  n = mcu->lines.size();
  run(CmdType::PLAY_INDEX, 3, 2 * POLL_MS);
  assertRightClipOrBadindex(n, "t 02-LongClipName.bin\n");
}

// Review 2026-12 (fifth): the same for the second read of #HLFG and #HLFT,
// which listingAgain takes as beginning at the card's first clip by its own
// rule (the first read ended before any clip, and the wait read nothing).
// Here the pause after the listing's first line (1.5 s) ends just as that
// wait gives up: the first clips wait in the UART's buffer, the second
// read's drain() drops three of them, and the read begins at the 4th clip.
// Taken as clean, it played the 74th clip for #HLFG71.
class DrainRaceMcu : public FakeMcu {
 public:
  bool armed = false;
  int collectChunks(void (*feed)(void* ctx, const char* b, size_t n), void* ctx, uint32_t quietMs,
                    uint32_t maxMs) override {
    const int n = FakeMcu::collectChunks(feed, ctx, quietMs, maxMs);
    if (armed && n == 0 && quietMs == LIST_QUIET_MS && listRest.size() > 3 * 20) {
      armed = false;
      drainBytes += 3 * 20;                          // three clip lines in the buffer when the "s" goes
      listRest = listRest.substr(3 * 20);
      restWait = 0;
    }
    return n;
  }
};

void test_bytes_drained_before_the_second_listing_read_make_it_unclean() {
  DrainRaceMcu* m = new DrainRaceMcu();
  useMcu(m);
  mcu->streamChunks = true;
  mcu->list = "DCIM recv file list\n" + longListing(80);
  mcu->listGapAt = 20;                               // after that first line, in every listing
  mcu->listGapMs = 1500;
  fan->begin(0);
  mcu->idle(2000);
  fan->poll(POLL_MS);                                // answered: the first read starts clean
  m->armed = true;
  size_t n = mcu->lines.size();
  const int s = mcu->count("s\n");
  run(CmdType::PLAY_INDEX, 71, POLL_MS);
  TEST_ASSERT_EQUAL(s + 2, mcu->count("s\n"));      // the second read went (the drain race needs it)
  assertRightClipOrBadindex(n, "t 70-LongClipName.bin\n");
}

// #HLFC: a refresh that did not come right after an answer asks get_playinfo
// first (twice if need be). Here the MCU, paused in another reader's
// listing, answers neither in time, and the refresh's read begins with that
// listing's rest: the count and #HLFD's line from before stay, err=timeout,
// idx=0. Once the MCU has answered, the next #HLFC reads the card again.
void test_catalog_refresh_that_begins_past_the_first_clip_keeps_the_old() {
  mcu->streamChunks = true;
  fan->begin(0);
  fan->poll(POLL_MS);
  TEST_ASSERT_EQUAL(1, fan->status().fileIndex);
  mcu->listRest = "51-Rest.bin\n52-Rest.bin\n";
  mcu->restWait = 1300;                              // past both get_playinfo and their settles
  mcu->rx += 100;
  size_t n = mcu->lines.size();
  run(CmdType::CATALOG_REFRESH, 0, POLL_MS);
  TEST_ASSERT_EQUAL(4, fan->clipCount());
  char out[holofan::REPLY_MAX + 1];
  fan->catalogLine().format(out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING_LEN("#HL:FANDCIM n=4 1=02-Name.bin", out, 29);
  TEST_ASSERT_EQUAL_STRING("timeout", fan->status().err);
  TEST_ASSERT_EQUAL(0, fan->status().fileIndex);
  TEST_ASSERT_EQUAL_STRING("get_playinfo\n", mcu->lines[n].c_str());   // asked first
  fan->poll(2 * POLL_MS);
  run(CmdType::CATALOG_REFRESH, 0, 2 * POLL_MS);
  TEST_ASSERT_EQUAL(4, fan->clipCount());
  TEST_ASSERT_EQUAL_STRING("none", fan->status().err);
  TEST_ASSERT_EQUAL(1, fan->status().fileIndex);
}

// A clip lease (upload, delete) may change the card's first clip: the
// refresh after it asks get_playinfo first, and with that answered its read
// begins at the new first clip, which the next reads are checked against.
// Review 2026-12 (third): an MCU busy right after an upload may leave the
// get_playinfo before the end-of-upload refresh unanswered. The refresh asks
// once more before its read, so one lost answer does not leave n= and
// #HLFD's line from before the upload.
void test_refresh_after_a_lease_asks_again_when_the_mcu_is_silent() {
  fan->begin(0);
  fan->beginLease();
  mcu->list = "01-New.bin\n02-Name.bin\n03-Name.bin\n04-Name.bin\n05-Name.bin\n";
  fan->endLease(true);
  mcu->silentPlay = 1;
  const int asked = mcu->count("get_playinfo\n");
  run(CmdType::CATALOG_REFRESH);
  TEST_ASSERT_EQUAL(asked + 2, mcu->count("get_playinfo\n"));
  TEST_ASSERT_EQUAL(5, fan->clipCount());
  TEST_ASSERT_EQUAL_STRING("none", fan->status().err);
}

// Review 2026-12 (third): a reply that holds "PlayInfo" only inside a clip
// name (an MCU that dropped get_playinfo while it printed a listing with
// "05-PlayInfoDemo.bin" in it) is a sign of life but no answer: a listing
// read of ours is still owed, so the next listing read waits first. A reply
// that parses after such a piece is an answer.
void test_a_clip_named_playinfo_is_no_answer() {
  fan->begin(0);                                     // READY's listing: no answer since
  mcu->playinfo = "05-PlayInfoDemo.bin\n06-Other.bin\n";
  fan->poll(POLL_MS);
  TEST_ASSERT_EQUAL((int)FanState::READY, (int)fan->status().state);
  size_t n = mcu->lines.size();
  fan->forgetNames();                                // 0.9.29: the card's listing read, as before
  run(CmdType::PLAY_SLOT, 3, POLL_MS);
  TEST_ASSERT_EQUAL_STRING("get_playinfo\n", mcu->lines[n].c_str());   // asked first: no answer either
  TEST_ASSERT_EQUAL_STRING("s\n", mcu->lines[n + 1].c_str());
  TEST_ASSERT_EQUAL_UINT32(LIST_QUIET_MS, mcu->longestSettleAfter(n));   // the wait before that "s"
  mcu->playinfo = "05-PlayInfoDemo.bin\nPlayInfo \"03-Name.bin\" playing 1 24\n";
  fan->poll(2 * POLL_MS);
  n = mcu->lines.size();
  run(CmdType::PLAY_SLOT, 4, 2 * POLL_MS);
  TEST_ASSERT_EQUAL_STRING("s\n", mcu->lines[n].c_str());
  TEST_ASSERT_EQUAL_UINT32(0, mcu->settleQuietAfter(n - 1));   // answered: no wait
}

// Review 2026-12 (fourth): READY can also come from such a reply, through
// recover() (get_setting silent, "PlayInfo" in the reply, nothing parsed).
// becomeReady took the MCU as having answered all the same, so READY's
// listing read passed as clean: its count and first clip came from a read
// that began with the rest of the listing the MCU was printing (lead).
// Only a READY from a reply that parses makes that read clean.
class LeadingRestMcu : public FakeMcu {
 public:
  std::string lead;                    // comes first in the next "s" read, after its drain
  int transactChunks(const char* line, uint32_t timeoutMs, void (*feed)(void* ctx, const char* b, size_t n), void* ctx,
                     uint32_t quietMs = CHUNK_QUIET_MS) override {
    if (!lead.empty()) { listRest = lead; restWait = 0; lead.clear(); }
    return FakeMcu::transactChunks(line, timeoutMs, feed, ctx, quietMs);
  }
};

static void readyFromAnUnparsedReply(LeadingRestMcu& m) {
  m.streamChunks = true;
  m.silentSettings = 1000;
  m.playinfo = "05-PlayInfoDemo.bin\n06-Other.bin\n";
  m.lead = "07-Other.bin\n08-Other.bin\n";
}

void test_ready_from_an_unparsed_reply_reads_no_clean_listing() {
  LeadingRestMcu m;
  FanController f(m);
  readyFromAnUnparsedReply(m);
  f.begin(0);
  TEST_ASSERT_EQUAL((int)FanState::READY, (int)f.status().state);
  TEST_ASSERT_EQUAL(0, f.clipCount());               // not 6, counted from the other listing's rest
  TEST_ASSERT_EQUAL_STRING("timeout", f.status().err);
  m.playinfo = "PlayInfo \"02-Name.bin\" playing 8 24\n";   // it answers now
  f.poll(POLL_MS);
  f.execute(Cmd(CmdType::CATALOG_REFRESH, 0), POLL_MS);
  TEST_ASSERT_EQUAL(4, f.clipCount());
  TEST_ASSERT_EQUAL(1, f.status().fileIndex);
  TEST_ASSERT_EQUAL_STRING("none", f.status().err);
}

// The same READY at a NOMCU retry (poll's recover()).
void test_ready_at_a_nomcu_retry_from_an_unparsed_reply_reads_no_clean_listing() {
  LeadingRestMcu m;
  FanController f(m);
  m.alive = false;
  f.begin(0);
  TEST_ASSERT_EQUAL((int)FanState::NOMCU, (int)f.status().state);
  m.alive = true;
  readyFromAnUnparsedReply(m);
  f.poll(NOMCU_RETRY_MS);
  TEST_ASSERT_EQUAL((int)FanState::READY, (int)f.status().state);
  TEST_ASSERT_EQUAL(0, f.clipCount());
  TEST_ASSERT_EQUAL_STRING("timeout", f.status().err);
}

// 0.9.29: a READY read that did not begin at the card's first clip keeps no
// names: #HLFT reads the card.
void test_play_slot_after_an_untrusted_ready_read_reads_the_card() {
  LeadingRestMcu m;
  FanController f(m);
  readyFromAnUnparsedReply(m);
  f.begin(0);
  m.playinfo = "PlayInfo \"02-Name.bin\" playing 8 24\n";
  f.poll(POLL_MS);
  const size_t before = m.lines.size();
  f.execute(Cmd(CmdType::PLAY_SLOT, 4), POLL_MS);
  bool listed = false;
  for (size_t i = before; i < m.lines.size(); i++) listed = listed || m.lines[i] == "s\n";
  TEST_ASSERT_TRUE(listed);
  TEST_ASSERT_EQUAL_STRING("t 04-Name.bin\n", m.last().c_str());
}

// A READY from a get_setting that parsed: what the MCU says between that
// answer and READY's listing read (an "mculog:" line, read by the settle
// after a get_playinfo it missed) leaves that read clean, as no "s" went out
// since the answer.
class MculogAfterAnswerMcu : public FakeMcu {
 public:
  std::string mculog = "mculog: sd ok\n";   // printed once get_setting has been answered
  bool answered = false;
  int transact(const char* line, const char* needle, uint32_t timeoutMs, char* reply, size_t size) override {
    const int n = FakeMcu::transact(line, needle, timeoutMs, reply, size);
    if (strcmp(line, "get_setting\n") == 0 && n > 0) answered = true;
    return n;
  }
  int collect(char* buf, size_t size, uint32_t quietMs, uint32_t maxMs) override {
    int n = FakeMcu::collect(buf, size, quietMs, maxMs);
    if (answered && !mculog.empty()) {
      rx += (uint32_t)mculog.size();
      n += (int)mculog.size();
      mculog.clear();
    }
    return n;
  }
};

void test_ready_from_a_parsed_answer_reads_a_clean_listing() {
  MculogAfterAnswerMcu m;
  FanController f(m);
  m.silentPlay = 1;                                  // READY's get_playinfo missed: a settle follows it
  f.begin(0);
  TEST_ASSERT_TRUE(m.mculog.empty());                // that settle read the line
  TEST_ASSERT_EQUAL(4, f.clipCount());
  TEST_ASSERT_EQUAL_STRING("none", f.status().err);
}

// Review 2026-12 (fourth): no test covered the lease lines of the listing
// check. A clip lease (an upload here) may give the card a new first clip,
// so endLease(true) forgets the one known. Here the lease put 01-New.bin
// first; the MCU answers neither get_playinfo before the refresh (it is
// paused in another reader's listing, whose rest from the old first clip
// then begins the refresh's read). Checked against the old first clip, that
// read passed and showed idx=1 for 02-Name.bin, whose place is now 2.
void test_a_lease_that_changed_the_card_forgets_its_first_clip() {
  mcu->streamChunks = true;
  fan->begin(0);
  fan->poll(POLL_MS);
  fan->beginLease();
  mcu->list = "01-New.bin\n02-Name.bin\n03-Name.bin\n04-Name.bin\n05-Name.bin\n";
  fan->endLease(true);
  mcu->listRest = "02-Name.bin\n03-Name.bin\n04-Name.bin\n05-Name.bin\n";   // the old listing, from its first clip
  mcu->restWait = 2300;                              // past both get_playinfo and the wait before the "s"
  mcu->rx += 100;                                    // what that reader had from the MCU
  run(CmdType::CATALOG_REFRESH, 0, POLL_MS);
  TEST_ASSERT_EQUAL_STRING("timeout", fan->status().err);
  TEST_ASSERT_EQUAL(0, fan->status().fileIndex);     // never 1
  TEST_ASSERT_EQUAL(4, fan->clipCount());            // the count from before the lease
}

// beginLease: the lease talks to the MCU itself, and may list the card; it
// may leave a listing still printing that rxCount() does not show (here the
// rest of the lease's own listing, from the 41st clip, comes after the
// wait). So the listing read after a lease asks get_playinfo first, and is
// clean only after an answer: an MCU that answers nothing gets its first
// clip checked against the card's.
void test_a_listing_read_after_a_lease_is_not_clean_without_an_answer() {
  mcu->streamChunks = true;
  mcu->list = longListing(80);
  fan->begin(0);
  fan->poll(POLL_MS);                                // answered: nothing owed, clean
  fan->beginLease();
  fan->endLease(false);                              // a lease that changed nothing (a listing)
  mcu->listRest = mcu->list.substr(40 * 20);
  mcu->restWait = 1700;                              // past the get_playinfo, its settle and the wait
  size_t n = mcu->lines.size();
  run(CmdType::PLAY_INDEX, 2, POLL_MS);
  TEST_ASSERT_EQUAL_STRING("get_playinfo\n", mcu->lines[n].c_str());   // asked first: no answer
  assertRightClipOrBadindex(n, "t 01-LongClipName.bin\n");
}

void test_refresh_after_a_lease_takes_the_card_new_first_clip() {
  fan->begin(0);
  fan->beginLease();
  mcu->list = "01-New.bin\n02-Name.bin\n03-Name.bin\n04-Name.bin\n05-Name.bin\n";
  fan->endLease(true);
  size_t n = mcu->lines.size();
  run(CmdType::CATALOG_REFRESH);                     // the one queued at the lease's end
  TEST_ASSERT_EQUAL_STRING("get_playinfo\n", mcu->lines[n].c_str());
  TEST_ASSERT_EQUAL(5, fan->clipCount());
  TEST_ASSERT_EQUAL_STRING("none", fan->status().err);
  run(CmdType::PLAY_INDEX, 1);                       // at once, before any poll
  TEST_ASSERT_EQUAL_STRING("t 01-New.bin\n", mcu->last().c_str());
  TEST_ASSERT_EQUAL_STRING("none", fan->status().err);
}

void test_play_slot_reaches_past_the_catalog() {
  std::string big;
  for (int i = 0; i < 40; i++) {
    char l[24];
    snprintf(l, sizeof(l), "%02d-Clip.bin\n", i);
    big += l;
  }
  mcu->list = big;
  fan->begin(0);
  TEST_ASSERT_EQUAL(40, fan->clipCount());           // 0.9.23: the true count, not 32
  run(CmdType::PLAY_SLOT, 39);
  TEST_ASSERT_EQUAL_STRING("t 39-Clip.bin\n", mcu->last().c_str());
}

static std::string longListing(int names) {
  std::string big;
  for (int i = 0; i < names; i++) {
    char l[32];
    snprintf(l, sizeof(l), "%02d-LongClipName.bin\n", i);
    big += l;
  }
  return big;
}

// Review 2026-11: transact() returns when the 1 KB reply buffer is full, with
// the MCU still printing the listing; the next line then went to a busy
// MCU, which drops or misreads it. The rest is drained first. 0.9.23: the
// refresh reads through transactChunks; here McuLink's default (1 KB, then
// the settle), which McuUart replaces with a read of the whole listing.
void test_catalog_longer_than_the_reply_buffer_is_drained_first() {
  mcu->list = longListing(80);                       // 1600 bytes
  fan->begin(0);
  size_t s = mcu->indexOf("s\n");
  TEST_ASSERT_TRUE(s != (size_t)-1);
  TEST_ASSERT_TRUE(mcu->settledAfter(s));
  TEST_ASSERT_EQUAL_UINT32(LIST_QUIET_MS, mcu->settleQuietAfter(s));
  run(CmdType::CATALOG_REFRESH);                     // #HLFC
  size_t s2 = mcu->indexOf("s\n", 1);
  TEST_ASSERT_TRUE(s2 != (size_t)-1);
  TEST_ASSERT_TRUE(mcu->settledAfter(s2));
}

// 0.9.23: the refresh streams the whole listing, so the count and #HLFD's n=
// are the card's, past 32 and past 1 KB; the line still fits one mesh command.
void test_catalog_refresh_counts_a_streamed_listing_over_1kb() {
  mcu->streamChunks = true;
  mcu->list = longListing(80);
  fan->begin(0);
  TEST_ASSERT_EQUAL(80, fan->clipCount());
  TEST_ASSERT_EQUAL(1, (int)mcu->chunkQuiet.size());
  TEST_ASSERT_EQUAL_UINT32(CHUNK_QUIET_MS, mcu->chunkQuiet[0]);   // the refresh's window, as before
  // 0.9.19's drain, kept: after a listing over 1 KB the MCU gets LIST_QUIET_MS
  // of quiet before the next line, as when the refresh read only 1 KB of it.
  size_t at = mcu->indexOf("s\n");
  TEST_ASSERT_TRUE(mcu->settledAfter(at));
  TEST_ASSERT_EQUAL_UINT32(LIST_QUIET_MS, mcu->settleQuietAfter(at));
  char out[holofan::REPLY_MAX + 1];
  int n = fan->catalogLine().format(out, sizeof(out));
  TEST_ASSERT_LESS_OR_EQUAL((int)holofan::REPLY_MAX, n);
  TEST_ASSERT_EQUAL_STRING_LEN("#HL:FANDCIM n=80 1=00-LongClipName.bin 2=01-", out, 44);
}

// A listing that fits needs no extra wait.
void test_streamed_catalog_that_fits_is_not_settled() {
  mcu->streamChunks = true;
  fan->begin(0);
  TEST_ASSERT_EQUAL(4, fan->clipCount());
  TEST_ASSERT_FALSE(mcu->settledAfter(mcu->indexOf("s\n")));
}

void test_catalog_that_fits_is_not_settled() {
  fan->begin(0);
  size_t s = mcu->indexOf("s\n");
  TEST_ASSERT_TRUE(s != (size_t)-1);
  TEST_ASSERT_FALSE(mcu->settledAfter(s));
}

// The same for #HLFT's listing: "t <name>" does not follow a cut listing at once.
void test_play_slot_after_a_cut_listing_settles_before_t() {
  mcu->list = longListing(80);
  fan->begin(0);
  fan->forgetNames();                                // 0.9.29: the card's listing read, as before
  run(CmdType::PLAY_SLOT, 3);
  size_t s = mcu->indexOf("s\n", 1);
  TEST_ASSERT_TRUE(s != (size_t)-1);
  TEST_ASSERT_TRUE(mcu->settledAfter(s));
  TEST_ASSERT_EQUAL_UINT32(LIST_QUIET_MS, mcu->settleQuietAfter(s));
  TEST_ASSERT_EQUAL_STRING("t 03-LongClipName.bin\n", mcu->lines[s + 1].c_str());
}

// Review 2026-11: clip names went into RTERM lines as the MCU gave them. A
// '^' splits a WCB line and other bytes are not plain text: as #HLFS's
// name=, every such byte is shown as '?'.
void test_boot_line_shows_a_safe_clip_name() {
  mcu->playinfo = "PlayInfo \"02-Na^me \x01x.bin\" playing 8 24\n";
  fan->begin(0);
  char out[160];
  TEST_ASSERT_TRUE(fan->formatBoot(out, sizeof(out)) > 0);
  TEST_ASSERT_EQUAL_STRING("[fan] MCU at connect: ble on, loop all, br 2, vol 3, angle 164; playing 02-Na?me??x.bin 8/24",
                           out);
}

void test_unprompted_clip_change_shows_safe_names() {
  mcu->setting = "setting on one 2 2 164 F-S12\n";
  mcu->playinfo = "PlayInfo \"02-A^B.bin\" playing 8 24\n";
  fan->begin(0);
  mcu->playinfo = "PlayInfo \"03-C D^.bin\" playing 1 24\n";
  fan->poll(POLL_MS);
  char out[120];
  TEST_ASSERT_TRUE(fan->takeUnprompted(out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("clip 02-A?B.bin->03-C?D?.bin", out);
  TEST_ASSERT_EQUAL_STRING("03-C?D?.bin", fan->status().fileName);   // #HLFS, as before
}

void test_restore_report_shows_a_safe_clip_name() {
  mcu->setting = "setting on one 2 2 164 F-S12\n";
  mcu->playinfo = "PlayInfo \"02-Na^me.bin\" playing 8 24\n";
  mcu->list = "02-Na^me.bin\n04-Name.bin\n";
  fan->begin(0);
  fan->beginLease();
  mcu->playinfo = "PlayInfo \"04-Name.bin\" playing 1 24\n";
  fan->endLease(true);
  fan->poll(POLL_MS);
  TEST_ASSERT_EQUAL(1, mcu->count("t 02-Na^me.bin\n"));              // the MCU still gets the real name
  char out[120];
  TEST_ASSERT_TRUE(fan->takeLeaseReport(out, sizeof(out)));
  TEST_ASSERT_NOT_NULL(strstr(out, "restored clip 02-Na?me.bin"));
  TEST_ASSERT_NULL(strchr(out, '^'));
}

void test_play_slot_needs_the_mcu() {
  mcu->alive = false;
  fan->begin(0);
  size_t n = mcu->lines.size();
  run(CmdType::PLAY_SLOT, 4);
  TEST_ASSERT_EQUAL(n, mcu->lines.size());
  TEST_ASSERT_EQUAL_STRING("nomcu", fan->status().err);
}

// Volume never read (get_setting silent): a mute saves the wanted volume, 1.
void test_unmute_with_unknown_volume_goes_to_1() {
  mcu->setting = "";
  fan->begin(0);
  run(CmdType::MUTE);
  run(CmdType::UNMUTE);
  TEST_ASSERT_EQUAL_STRING("m 1\n", mcu->last().c_str());
  TEST_ASSERT_EQUAL(1, fan->status().volume);
}

// Any reply carrying "PlayInfo" proves the MCU is alive, parsed or not.
void test_unparseable_playinfo_keeps_ready() {
  fan->begin(0);
  mcu->playinfo = "PlayInfo garbage\n";
  uint32_t t = 0;
  for (int i = 0; i < POLL_MISSES_NOMCU + 3; i++) { t += POLL_MS; fan->poll(t); }
  TEST_ASSERT_EQUAL((int)FanState::READY, (int)fan->status().state);
  TEST_ASSERT_EQUAL_STRING("02-Name.bin", fan->status().fileName);   // not clobbered
}

void test_playinfo_name_sanitized() {
  fan->begin(0);
  mcu->playinfo = "PlayInfo \"a^b\xC3\xA9 c.bin\" playing 1 2\n";
  fan->poll(POLL_MS);
  TEST_ASSERT_EQUAL_STRING("a?b???c.bin", fan->status().fileName);
  char out[256];
  TEST_ASSERT_GREATER_THAN(0, holofan::formatStatus(fan->status(), out, sizeof(out)));
  TEST_ASSERT_NULL(strchr(out, '^'));
  TEST_ASSERT_GREATER_THAN(0, fan->catalogLine().format(out, sizeof(out)));
  TEST_ASSERT_NULL(strchr(out, '^'));
}

void test_catalog_never_carries_caret() {
  mcu->list = "02-Name.bin\na^b.bin\n03-Name.bin\n";
  fan->begin(0);
  TEST_ASSERT_EQUAL(2, fan->clipCount());
  char out[256];
  fan->catalogLine().format(out, sizeof(out));
  TEST_ASSERT_NULL(strchr(out, '^'));
}

void test_mark_no_link() {
  fan->markNoLink();
  TEST_ASSERT_EQUAL((int)FanState::NOMCU, (int)fan->status().state);
  TEST_ASSERT_EQUAL_STRING("nouart", fan->status().err);
}

void test_catalog_refresh() {
  fan->begin(0);
  mcu->list = "07-New.bin\n";
  run(CmdType::CATALOG_REFRESH);
  TEST_ASSERT_EQUAL(1, fan->clipCount());
  char out[holofan::REPLY_MAX + 1];
  fan->catalogLine().format(out, sizeof(out));
  TEST_ASSERT_EQUAL_STRING("#HL:FANDCIM n=1 1=07-New.bin", out);
  TEST_ASSERT_EQUAL(0, fan->status().fileIndex);   // 02-Name.bin is no longer listed
}

// 0.9.25: seen on a fan, "MCU READY: 0 clips" after a power-up with 47 clips
// on the card: the read after the volume change brought no name.
void test_begin_asks_again_for_a_listing_without_names() {
  mcu->listFirst = {"", "mculog:volume.\n"};
  fan->begin(0);
  TEST_ASSERT_EQUAL(4, fan->clipCount());
  TEST_ASSERT_EQUAL_STRING("none", fan->status().err);
  TEST_ASSERT_EQUAL(3, mcu->count("s\n"));
  TEST_ASSERT_TRUE(mcu->settledAfter(mcu->indexOf("s\n", 0)));
  TEST_ASSERT_TRUE(mcu->settledAfter(mcu->indexOf("s\n", 1)));
}

void test_begin_reads_a_good_listing_once() {
  fan->begin(0);
  TEST_ASSERT_EQUAL(1, mcu->count("s\n"));
}

// An empty card answers without a name every time: no clips, and no error.
void test_an_empty_card_is_believed_after_three_reads() {
  mcu->list = "mculog:list.\n";
  fan->begin(0);
  TEST_ASSERT_EQUAL(0, fan->clipCount());
  TEST_ASSERT_EQUAL_STRING("none", fan->status().err);
  TEST_ASSERT_EQUAL(3, mcu->count("s\n"));
}

void test_play_slot_asks_again_for_a_listing_without_names() {
  fan->begin(0);
  mcu->listFirst = {"mculog:volume.\n", ""};
  run(CmdType::PLAY_SLOT, 4);
  TEST_ASSERT_EQUAL_STRING("t 04-Name.bin\n", mcu->last().c_str());
  TEST_ASSERT_EQUAL_STRING("none", fan->status().err);
}

// 0.9.25: the first "s" goes unanswered (the MCU was busy and dropped it):
// asked again, not a timeout (merge review, 0.9.27).
void test_play_slot_asks_again_after_a_silent_listing() {
  fan->begin(0);
  mcu->listFirst = {""};
  run(CmdType::PLAY_SLOT, 4);
  TEST_ASSERT_EQUAL_STRING("t 04-Name.bin\n", mcu->last().c_str());
  TEST_ASSERT_EQUAL_STRING("none", fan->status().err);
}

void test_play_index_asks_again_after_a_silent_listing() {
  fan->begin(0);
  mcu->listFirst = {""};
  size_t n = mcu->lines.size();
  run(CmdType::PLAY_INDEX, 2);
  TEST_ASSERT_EQUAL_STRING("t 03-Name.bin\n", playsSince(n).c_str());
  TEST_ASSERT_EQUAL_STRING("none", fan->status().err);
}

void test_play_index_without_any_listing_is_timeout() {
  fan->begin(0);
  mcu->list = "";
  size_t n = mcu->lines.size();
  run(CmdType::PLAY_INDEX, 3);
  TEST_ASSERT_EQUAL_STRING("timeout", fan->status().err);
  TEST_ASSERT_EQUAL_STRING("", playsSince(n).c_str());
}

void test_play_slot_without_any_listing_is_timeout() {
  fan->begin(0);
  mcu->list = "";
  fan->forgetNames();                                // 0.9.29: the card's listing read, as before
  run(CmdType::PLAY_SLOT, 4);
  TEST_ASSERT_EQUAL_STRING("timeout", fan->status().err);
  TEST_ASSERT_EQUAL(0, mcu->count("t 04-Name.bin\n"));
}

// A listing with names but not this one: read once more (0.9.23), not a
// third time (0.9.25's third read is only for a listing with no name).
void test_play_slot_missing_reads_twice() {
  fan->begin(0);
  int before = mcu->count("s\n");
  run(CmdType::PLAY_SLOT, 77);
  TEST_ASSERT_EQUAL_STRING("noslot", fan->status().err);
  TEST_ASSERT_EQUAL(before + 2, mcu->count("s\n"));
}

// 0.9.26: every clip repeats until told otherwise. The MCU comes up in loop
// all; the fan sets loop one at every connect, after the volume.
void test_connect_sets_loop_one_after_the_volume() {
  fan->begin(0);
  TEST_ASSERT_EQUAL(1, mcu->count("i\n"));
  TEST_ASSERT_TRUE(mcu->indexOf("m 1\n") < mcu->indexOf("i\n"));
  TEST_ASSERT_TRUE(mcu->settledAfter(mcu->indexOf("i\n")));
  TEST_ASSERT_FALSE(fan->status().loopAll);
  TEST_ASSERT_FALSE(fan->wantedLoopAll());
  char out[UNPROMPTED_MAX];
  fan->poll(SETTINGS_POLL_MS);                     // our own change: not reported, not sent again
  TEST_ASSERT_EQUAL(1, mcu->count("i\n"));
  TEST_ASSERT_FALSE(fan->takeUnprompted(out, sizeof(out)));
}

void test_connect_in_loop_one_sends_no_loop_line() {
  mcu->setting = "setting on one 2 1 164 F-S12\n";
  fan->begin(0);
  TEST_ASSERT_EQUAL(0, mcu->count("i\n"));
  TEST_ASSERT_EQUAL(0, mcu->count("j\n"));
}

void test_loop_all_asked_for_is_kept_at_the_next_connect() {
  fan->begin(0);
  run(CmdType::LOOP, 1);
  TEST_ASSERT_TRUE(fan->wantedLoopAll());
  int ones = mcu->count("i\n");
  mcu->alive = false;                              // the MCU goes away, and comes back in loop all
  for (int i = 0; i < POLL_MISSES_NOMCU; i++) fan->poll(POLL_MS * (i + 1));
  TEST_ASSERT_EQUAL((int)FanState::NOMCU, (int)fan->status().state);
  mcu->alive = true;
  mcu->setting = "setting on all 2 3 164 F-S12\n";
  fan->poll(POLL_MS * 10 + NOMCU_RETRY_MS);
  TEST_ASSERT_EQUAL((int)FanState::READY, (int)fan->status().state);
  TEST_ASSERT_EQUAL(ones, mcu->count("i\n"));
  TEST_ASSERT_TRUE(fan->status().loopAll);
}

// A remote or the phone app: reported, and left alone until the next connect.
void test_a_loop_change_behind_our_back_is_reported_not_undone() {
  fan->begin(0);
  mcu->setting = "setting on all 2 1 164 F-S12\n";
  fan->poll(SETTINGS_POLL_MS);
  char out[UNPROMPTED_MAX];
  TEST_ASSERT_TRUE(fan->takeUnprompted(out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("loop one->all", out);
  TEST_ASSERT_EQUAL(1, mcu->count("i\n"));
}

// No answer to "s": keep the count and #HLFD line we had.
void test_catalog_refresh_timeout_keeps_old() {
  fan->begin(0);
  mcu->list = "";
  run(CmdType::CATALOG_REFRESH);
  TEST_ASSERT_EQUAL(4, fan->clipCount());
  TEST_ASSERT_EQUAL_STRING("timeout", fan->status().err);
}

// Names come from the MCU; one that cannot be framed safely never reaches the wire.
void test_unsafe_names_never_listed() {
  fan->begin(0);
  mcu->list = "02-Name.bin\nbad name.bin\nv\n";
  run(CmdType::CATALOG_REFRESH);
  TEST_ASSERT_EQUAL(1, fan->clipCount());
}

void test_send_failure_reported() {
  fan->begin(0);
  mcu->sendOk = false;
  run(CmdType::PAUSE);
  TEST_ASSERT_EQUAL_STRING("txfail", fan->status().err);
  mcu->sendOk = true;
  run(CmdType::PAUSE);
  TEST_ASSERT_EQUAL_STRING("none", fan->status().err);
}

void test_queries_and_power_are_not_actions() {
  fan->begin(0);
  size_t before = mcu->lines.size();
  run(CmdType::STATUS);
  run(CmdType::CATALOG_DUMP);
  run(CmdType::POWER_ON);
  run(CmdType::POWER_OFF);
  TEST_ASSERT_EQUAL(before, mcu->lines.size());
}

// Nothing the controller can be asked to do ever puts a line starting with 'v' on the wire.
void test_never_sends_v() {
  fan->begin(0);
  for (int t = (int)CmdType::NONE; t <= (int)CmdType::STATUS; t++)
    for (int p = -1; p <= 40; p++) run((CmdType)t, p);
  for (const auto& l : mcu->lines) TEST_ASSERT_NOT_EQUAL('v', l[0]);
}

// The MCU is alive and playing but no longer answers get_setting (seen in
// the droid after the C2 rebooted at power-up): a PlayInfo reply is proof
// of life, so the fan must still come up READY.
void test_begin_ready_on_playinfo_only() {
  mcu->setting = "";
  fan->begin(0);
  TEST_ASSERT_EQUAL((int)FanState::READY, (int)fan->status().state);
  TEST_ASSERT_TRUE(fan->mcuAnswered());
  TEST_ASSERT_EQUAL(4, fan->clipCount());
  TEST_ASSERT_EQUAL_STRING("02-Name.bin", fan->status().fileName);
}

void test_nomcu_recovers_on_playinfo_and_rewakes() {
  mcu->alive = false;
  fan->begin(0);
  int wakes = mcu->wakes;
  mcu->alive = true;
  mcu->setting = "";
  fan->poll(NOMCU_RETRY_MS);
  TEST_ASSERT_EQUAL(wakes + 1, mcu->wakes);        // wake bytes sent again before retrying
  TEST_ASSERT_EQUAL((int)FanState::READY, (int)fan->status().state);
}

void test_tries_counted() {
  mcu->alive = false;
  fan->begin(0);
  TEST_ASSERT_EQUAL(SETTING_TRIES + 1, fan->queryTries());   // 21 get_setting + 1 get_playinfo
}

// 0.9.22 (clip lists): the seams the list runner drives the controller through.
void test_poll_settings_only_keeps_playinfo_due() {
  FakeMcu m; FanController f(m); f.begin(0); m.lines.clear();
  f.poll(SETTINGS_POLL_MS + 1, POLL_SETTINGS);
  TEST_ASSERT_EQUAL(1, m.count("get_setting\n")); TEST_ASSERT_EQUAL(0, m.count("get_playinfo\n"));
  f.poll(SETTINGS_POLL_MS + 2, POLL_ALL);
  TEST_ASSERT_EQUAL(1, m.count("get_playinfo\n"));
}
void test_poll_without_ble_bit_never_switches() {
  FakeMcu m; m.setting = "setting off all 2 3 164 F-S12\n"; FanController f(m); f.begin(0);
  f.wantBluetooth(true); m.lines.clear();
  f.poll(SETTINGS_POLL_MS + 1, POLL_SETTINGS | POLL_PLAYINFO);
  TEST_ASSERT_EQUAL(0, m.count("c\n"));
  f.poll(2 * SETTINGS_POLL_MS + 2, POLL_ALL);
  TEST_ASSERT_EQUAL(1, m.count("c\n"));
}
void test_read_play_results_and_asked_at() {
  FakeMcu m; FanController f(m); f.setClock(testNow); f.begin(0); g_clock = 4242;
  PlayInfo p; uint32_t asked = 0; uint32_t before = f.playParsed();
  TEST_ASSERT_EQUAL(1, f.readPlay(p, true, &asked));
  TEST_ASSERT_EQUAL_UINT32(4242, asked); TEST_ASSERT_EQUAL_UINT32(4242, f.playAskedAt());
  TEST_ASSERT_EQUAL_UINT32(before + 1, f.playParsed());
  m.playinfo = "PlayInfo\n";                                          // answered, not parsed
  TEST_ASSERT_EQUAL(0, f.readPlay(p, false, nullptr));
  size_t settles = m.settles.size();
  m.alive = false;
  TEST_ASSERT_EQUAL(-1, f.readPlay(p, false, nullptr));
  TEST_ASSERT_EQUAL(settles, m.settles.size());                       // no settle when not asked for
  m.playinfo = "PlayInfo \"\" stopped 0 0\n"; m.alive = true;
  TEST_ASSERT_EQUAL(1, f.readPlay(p, true, nullptr));
}
void test_playing_name_is_the_full_name() {
  FakeMcu m;
  m.playinfo = "PlayInfo \"21-A-forty-character-long-name-xxxx.bin\" playing 1 9\n";
  FanController f(m); f.begin(0);
  TEST_ASSERT_EQUAL_STRING("21-A-forty-character-long-name-xxxx.bin", f.playingName());
  TEST_ASSERT_EQUAL(24, (int)strlen(f.status().fileName));
}
void test_note_own_clip_is_not_unprompted() {
  FakeMcu m; m.setting = "setting off one 2 3 164 F-S12\n"; FanController f(m); f.begin(0);
  f.noteOwnClip("03-Name.bin");
  m.playinfo = "PlayInfo \"03-Name.bin\" playing 1 24\n";
  f.poll(6000); char t[UNPROMPTED_MAX];
  TEST_ASSERT_FALSE(f.takeUnprompted(t, sizeof(t)));
  TEST_ASSERT_EQUAL_STRING("03-Name.bin", f.playingName());
  m.playinfo = "PlayInfo \"04-Name.bin\" playing 1 24\n";
  f.poll(12000);
  TEST_ASSERT_TRUE(f.takeUnprompted(t, sizeof(t)));
}
void test_note_own_clip_cancels_pending_restore() {                    // Review Focus 2
  FakeMcu m; m.setting = "setting on one 2 3 164 F-S12\n";            // loop one, as a list keeps it: in loop
  FanController f(m); f.begin(0);                                     // all the restore sends no t anyway
  f.beginLease(); m.playinfo = "PlayInfo \"05-Name.bin\" playing 1 24\n"; f.endLease(true);   // was 02-Name.bin
  TEST_ASSERT_TRUE(f.restorePending());
  f.noteOwnClip("05-Name.bin");
  for (uint32_t t = 1000; t < 40000; t += 3000) f.poll(t);
  TEST_ASSERT_EQUAL(0, m.count("t 02-Name.bin\n"));
  TEST_ASSERT_FALSE(f.restorePending());
}
void test_loop_known_and_list_start_ignored() {
  FakeMcu m; FanController f(m); f.begin(0);
  TEST_ASSERT_TRUE(f.loopKnown());                                    // begin read the settings
  m.lines.clear(); f.execute(Cmd(CmdType::LIST_START, 1), 100);
  TEST_ASSERT_EQUAL(0, (int)m.lines.size());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_begin_ready_loads_settings_catalog_and_play);
  RUN_TEST(test_begin_silent_mcu_is_nomcu);
  RUN_TEST(test_nomcu_drops_actions);
  RUN_TEST(test_nomcu_recovers_on_retry);
  RUN_TEST(test_poll_cadence_and_update);
  RUN_TEST(test_play_slot_after_ready_plays_without_reading_the_card);
  RUN_TEST(test_play_slot_after_a_card_change_reads_the_card);
  RUN_TEST(test_play_slot_unchanged_lease_keeps_the_names);
  RUN_TEST(test_play_slot_not_kept_reads_the_card);
  RUN_TEST(test_play_slot_after_an_untrusted_ready_read_reads_the_card);
  RUN_TEST(test_a_play_goes_on_once_the_mcu_says_play_file);
  RUN_TEST(test_ready_goes_nomcu_after_silent_polls);
  RUN_TEST(test_play_index_sends_only_the_name);
  RUN_TEST(test_play_index_out_of_range);
  RUN_TEST(test_playback_schedules_quick_poll);
  RUN_TEST(test_simple_actions_map_to_mcu_letters);
  RUN_TEST(test_levels_out_of_range_ignored);
  RUN_TEST(test_mute_and_unmute_restore_volume);
  RUN_TEST(test_unmute_without_a_mute_does_nothing);
  RUN_TEST(test_volume_3_is_sent);
  RUN_TEST(test_connect_sets_volume_1);
  RUN_TEST(test_connect_at_volume_1_sends_nothing);
  RUN_TEST(test_connect_sends_a_dropped_volume_again);
  RUN_TEST(test_connect_volume_without_a_read_back_is_checked_later);
  RUN_TEST(test_a_volume_the_mcu_refuses_is_reported_once);
  RUN_TEST(test_a_commanded_volume_is_the_wanted_one);
  RUN_TEST(test_an_mcu_restart_sets_volume_1_again);
  RUN_TEST(test_the_volume_waits_out_a_clip_list);
  RUN_TEST(test_a_command_wins_over_a_volume_still_due);
  RUN_TEST(test_a_lease_with_no_known_volume_restores_the_wanted_one);
  RUN_TEST(test_reconnect_after_nomcu_sets_the_wanted_volume);
  RUN_TEST(test_unmute_with_unknown_volume_goes_to_1);
  RUN_TEST(test_unknown_volume_is_read_and_set_later);
  RUN_TEST(test_settings_are_read_every_period);
  RUN_TEST(test_periodic_read_reports_a_hidden_volume_change);
  RUN_TEST(test_unprompted_loop_ble_brightness_angle_changes_are_reported);
  RUN_TEST(test_commanded_changes_are_not_reported);
  RUN_TEST(test_raw_lines_rebaseline_silently);
  RUN_TEST(test_settings_checked_soon_after_a_lease);
  RUN_TEST(test_unprompted_clip_change_in_loop_one);
  RUN_TEST(test_commanded_clip_change_is_not_reported);
  RUN_TEST(test_loop_all_clip_changes_are_normal);
  RUN_TEST(test_late_first_settings_read_fills_the_boot_record);
  RUN_TEST(test_loop_one_starts_a_fresh_clip_baseline);
  RUN_TEST(test_forget_baseline_reads_settings_soon);
  RUN_TEST(test_mute_state_follows_the_mcu);
  RUN_TEST(test_post_lease_check_retries);
  RUN_TEST(test_restore_after_lease_puts_back_the_state);
  RUN_TEST(test_restore_after_lease_resumes_the_paused_clip);
  RUN_TEST(test_restore_after_lease_leaves_a_paused_fan_paused);
  RUN_TEST(test_restore_after_lease_respects_later_commands);
  RUN_TEST(test_restore_after_lease_skips_a_missing_clip);
  RUN_TEST(test_read_only_lease_restores_nothing);
  RUN_TEST(test_loop_all_playing_is_left_alone);
  RUN_TEST(test_back_to_back_leases_keep_the_first_snapshot);
  RUN_TEST(test_paused_before_a_dark_upload_gets_its_clip_back_paused);
  RUN_TEST(test_clip_restore_retries_without_playinfo);
  RUN_TEST(test_unknown_loop_mode_is_not_restored);
  RUN_TEST(test_restore_expires);
  RUN_TEST(test_hlfy_and_raw_lines_override_the_restore);
  RUN_TEST(test_bluetooth_switched_off_at_connect);
  RUN_TEST(test_bluetooth_already_off_sends_nothing);
  RUN_TEST(test_bluetooth_dont_care_by_default);
  RUN_TEST(test_bluetooth_turned_back_on_by_the_mcu_is_switched_off_and_reported);
  RUN_TEST(test_bluetooth_command_switches_and_reads_back);
  RUN_TEST(test_bluetooth_that_does_not_switch_is_reported_once);
  RUN_TEST(test_one_dropped_d_still_switches_off);
  RUN_TEST(test_stuck_bluetooth_rearms_when_it_reads_right);
  RUN_TEST(test_boot_record_keeps_the_settings_at_connect);
  RUN_TEST(test_boot_record_unknown_without_settings);
  RUN_TEST(test_settle_after_wake_and_after_a_silent_query);
  RUN_TEST(test_checked_volume_sets_and_reads_back);
  RUN_TEST(test_checked_volume_resends_a_dropped_line);
  RUN_TEST(test_checked_volume_reports_what_the_mcu_kept);
  RUN_TEST(test_checked_volume_silent_mcu_reports_0);
  RUN_TEST(test_checked_volume_needs_a_level);
  RUN_TEST(test_checked_volume_3_survives_polls_and_restores);
  RUN_TEST(test_checked_volume_waits_out_a_busy_mcu);
  RUN_TEST(test_checked_volume_nomcu_sends_unread);
  RUN_TEST(test_actions_let_the_mcu_settle);
  RUN_TEST(test_play_slot_plays_the_matching_name);
  RUN_TEST(test_play_slot_missing_is_noslot);
  RUN_TEST(test_begin_asks_again_for_a_listing_without_names);
  RUN_TEST(test_begin_reads_a_good_listing_once);
  RUN_TEST(test_an_empty_card_is_believed_after_three_reads);
  RUN_TEST(test_play_slot_asks_again_for_a_listing_without_names);
  RUN_TEST(test_play_slot_asks_again_after_a_silent_listing);
  RUN_TEST(test_play_index_asks_again_after_a_silent_listing);
  RUN_TEST(test_play_index_without_any_listing_is_timeout);
  RUN_TEST(test_play_slot_without_any_listing_is_timeout);
  RUN_TEST(test_play_slot_missing_reads_twice);
  RUN_TEST(test_connect_sets_loop_one_after_the_volume);
  RUN_TEST(test_connect_in_loop_one_sends_no_loop_line);
  RUN_TEST(test_loop_all_asked_for_is_kept_at_the_next_connect);
  RUN_TEST(test_a_loop_change_behind_our_back_is_reported_not_undone);
  RUN_TEST(test_play_slot_reaches_past_the_catalog);
  RUN_TEST(test_catalog_refresh_counts_a_streamed_listing_over_1kb);
  RUN_TEST(test_ready_reads_the_clip_before_the_listing);
  RUN_TEST(test_idx_past_32_from_a_streamed_listing);
  RUN_TEST(test_idx_follows_play_slot_and_play_index);
  RUN_TEST(test_play_index_reads_the_listing_each_time);
  RUN_TEST(test_play_index_past_32_and_past_1kb);
  RUN_TEST(test_play_index_without_a_listing_is_timeout);
  RUN_TEST(test_restore_learns_the_restored_clip_position);
  RUN_TEST(test_play_slot_reads_again_only_after_a_listing_without_it);
  RUN_TEST(test_play_slot_after_a_pause_in_a_long_listing);
  RUN_TEST(test_play_index_after_a_pause_in_a_long_listing);
  RUN_TEST(test_play_index_after_a_pause_when_a_busy_mcu_drops_s);
  RUN_TEST(test_no_second_listing_while_the_mcu_still_prints);
  RUN_TEST(test_no_listing_while_the_mcu_still_prints_an_owed_one);
  RUN_TEST(test_no_listing_right_after_a_refresh_whose_drain_ran_out);
  RUN_TEST(test_slow_listing_reads_do_not_make_an_asked_clip_unprompted);
  RUN_TEST(test_play_index_after_ready_refresh_cut_by_a_pause);
  RUN_TEST(test_play_slot_after_ready_refresh_cut_by_a_pause);
  RUN_TEST(test_play_index_right_after_a_catalog_refresh_cut_by_a_pause);
  RUN_TEST(test_a_listing_read_after_one_that_may_have_been_cut_settles_first);
  RUN_TEST(test_a_clean_listing_is_read_once_with_no_wait);
  RUN_TEST(test_ready_then_play_slot_asks_instead_of_waiting);
  RUN_TEST(test_an_answer_during_a_pause_never_plays_a_wrong_clip);
  RUN_TEST(test_an_answer_during_a_pause_never_shows_a_wrong_idx);
  RUN_TEST(test_an_answer_during_a_pause_with_no_first_clip_known_plays_no_wrong_clip);
  RUN_TEST(test_play_slot_plays_what_a_read_past_the_first_clip_found_at_once);
  RUN_TEST(test_play_slot_reads_again_when_it_found_the_read_first_clip);
  RUN_TEST(test_play_slot_reads_again_when_it_found_a_last_line_a_pause_cut);
  RUN_TEST(test_play_index_reads_again_when_a_read_begins_past_the_first_clip);
  RUN_TEST(test_play_index_when_both_reads_begin_past_the_first_clip);
  RUN_TEST(test_play_slot_when_both_reads_begin_past_the_first_clip);
  RUN_TEST(test_a_pause_over_3s_never_plays_a_wrong_clip);
  RUN_TEST(test_a_pause_over_3s_never_shows_a_wrong_idx);
  RUN_TEST(test_a_pause_before_the_first_clip);
  RUN_TEST(test_a_long_pause_before_the_first_clip);
  RUN_TEST(test_a_wait_that_hands_nothing_on_learns_nothing);
  RUN_TEST(test_play_index_after_a_read_cut_inside_the_first_clip_name);
  RUN_TEST(test_play_index_after_a_read_cut_where_the_rest_looks_like_a_clip);
  RUN_TEST(test_play_slot_after_a_read_cut_inside_the_first_clip_name);
  RUN_TEST(test_play_index_after_two_pauses);
  RUN_TEST(test_play_slot_after_two_pauses);
  RUN_TEST(test_play_index_when_the_wait_ends_inside_the_first_clip_name);
  RUN_TEST(test_bytes_drained_before_a_listing_read_make_it_unclean);
  RUN_TEST(test_bytes_drained_before_the_second_listing_read_make_it_unclean);
  RUN_TEST(test_catalog_refresh_that_begins_past_the_first_clip_keeps_the_old);
  RUN_TEST(test_ready_from_an_unparsed_reply_reads_no_clean_listing);
  RUN_TEST(test_ready_at_a_nomcu_retry_from_an_unparsed_reply_reads_no_clean_listing);
  RUN_TEST(test_ready_from_a_parsed_answer_reads_a_clean_listing);
  RUN_TEST(test_a_lease_that_changed_the_card_forgets_its_first_clip);
  RUN_TEST(test_a_listing_read_after_a_lease_is_not_clean_without_an_answer);
  RUN_TEST(test_refresh_after_a_lease_takes_the_card_new_first_clip);
  RUN_TEST(test_refresh_after_a_lease_asks_again_when_the_mcu_is_silent);
  RUN_TEST(test_a_clip_named_playinfo_is_no_answer);
  RUN_TEST(test_play_slot_needs_the_mcu);
  RUN_TEST(test_catalog_longer_than_the_reply_buffer_is_drained_first);
  RUN_TEST(test_catalog_that_fits_is_not_settled);
  RUN_TEST(test_streamed_catalog_that_fits_is_not_settled);
  RUN_TEST(test_play_slot_after_a_cut_listing_settles_before_t);
  RUN_TEST(test_boot_line_shows_a_safe_clip_name);
  RUN_TEST(test_unprompted_clip_change_shows_safe_names);
  RUN_TEST(test_restore_report_shows_a_safe_clip_name);
  RUN_TEST(test_unparseable_playinfo_keeps_ready);
  RUN_TEST(test_playinfo_name_sanitized);
  RUN_TEST(test_catalog_never_carries_caret);
  RUN_TEST(test_mark_no_link);
  RUN_TEST(test_catalog_refresh);
  RUN_TEST(test_catalog_refresh_timeout_keeps_old);
  RUN_TEST(test_unsafe_names_never_listed);
  RUN_TEST(test_send_failure_reported);
  RUN_TEST(test_queries_and_power_are_not_actions);
  RUN_TEST(test_never_sends_v);
  RUN_TEST(test_begin_ready_on_playinfo_only);
  RUN_TEST(test_nomcu_recovers_on_playinfo_and_rewakes);
  RUN_TEST(test_tries_counted);
  RUN_TEST(test_poll_settings_only_keeps_playinfo_due);
  RUN_TEST(test_poll_without_ble_bit_never_switches);
  RUN_TEST(test_read_play_results_and_asked_at);
  RUN_TEST(test_playing_name_is_the_full_name);
  RUN_TEST(test_note_own_clip_is_not_unprompted);
  RUN_TEST(test_note_own_clip_cancels_pending_restore);
  RUN_TEST(test_loop_known_and_list_start_ignored);
  return UNITY_END();
}
