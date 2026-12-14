// A clocked MCU for the list runner's tests. Every read and settle moves
// `now` on (fakeNow() returns it), so the runner's timing can be checked:
// settles by their quiet time, reads by their reply time or their whole
// timeout. Bytes from the MCU are kept with the time they arrive; a drain
// drops the ones already there, a read takes them in time order.
//
// It answers get_setting, get_playinfo and s from its fields. Each "t" gets
// "mculog:play file." after tReply's next value (empty: T_REPLY_MS; -1:
// none) and other bytes after tNoise's next value (-1 or empty: none).
// get_playinfo answers playinfoNext's replies first, one each; with
// playLagMs, the clip before the last "t" for that long after it.
#ifndef FAKE_TIMED_MCU_H
#define FAKE_TIMED_MCU_H
#include <unity.h>
#include <stdint.h>
#include <string.h>
#include <algorithm>
#include <deque>
#include <functional>
#include <string>
#include <vector>
#include "FanController.h"

struct Sent {
  std::string line;
  uint32_t at;
  bool drained;   // the input was drained just before this line went out
};

class FakeTimedMcu : public fanlogic::McuLink {
 public:
  uint32_t now = 1000;                       // fakeNow() returns g_mcu->now; every wait below advances it
  std::vector<Sent> sent;
  std::string setting = "setting off one 2 3 164 F-S12\n";
  std::string playinfo = "PlayInfo \"21-Imperial.bin\" playing 3 20\n";
  bool silent = false;                       // nothing answers anything
  bool playinfoSilent = false;
  bool followPlays = true;                   // every t sent makes playinfo name its clip ("playing 0 <s>")
  uint32_t playLagMs = 0;                    // with followPlays: PlayInfo names the clip before for this long after a t
  std::deque<std::string> playinfoNext;      // per get_playinfo answered: these replies first, one each
  static constexpr uint32_t PLAYINFO_REPLY_MS = 20;     // a get_playinfo answer comes this long after the line
  static constexpr uint32_t SETTING_REPLY_MS = 20;      // a get_setting answer
  static constexpr uint32_t LISTING_REPLY_MS = 20;      // the first byte of an s listing
  static constexpr uint32_t T_REPLY_MS = 168;           // "play file" after a t when tReply is empty
  static constexpr uint32_t TRANSACT_QUIET_MS = 350;    // transact() with no needle ends after this quiet
  static constexpr const char* PLAY_REPLY = "mculog:play file.\n";
  static constexpr const char* NOISE = "mculog:busy\n";
  std::string listing = "21-Imperial.bin\n16-Cantina.bin\n10-Logo.bin\n15-Holo.bin\n";
  std::string listingLate; uint32_t listingGapMs = 0;   // more listing after a gap of quiet
  std::deque<int> tReply;                    // per t sent: ms until "mculog:play file." (-1: none); empty: 168
  std::deque<int> tNoise;                    // per t sent: ms until other bytes (-1 or empty: none)
  std::function<void(const std::string&)> onSend;   // after each write: a person's command arriving
  std::function<void()> onCollect;           // as each collect() (a settle) starts: what the mesh task would see

  int count(const std::string& line) const {
    int n = 0;
    for (const auto& s : sent)
      if (s.line == line) n++;
    return n;
  }
  std::vector<uint32_t> times(const std::string& line) const {
    std::vector<uint32_t> out;
    for (const auto& s : sent)
      if (s.line == line) out.push_back(s.at);
    return out;
  }
  // Other bytes ("mculog:busy") every everyMs, from afterMs on for forMs: an MCU that keeps talking.
  void babble(uint32_t afterMs, uint32_t forMs, uint32_t everyMs) {
    for (uint32_t t = afterMs; t < afterMs + forMs; t += everyMs) arrive(t, NOISE);
  }
  const Sent& first(const std::string& line) const {
    for (const auto& s : sent)
      if (s.line == line) return s;
    TEST_FAIL_MESSAGE(("never sent: " + line).c_str());
    return sent.front();   // not reached
  }

  // --- McuLink
  void wake() override {}
  bool send(const char* line) override {
    write(line, false);
    return true;
  }
  bool drainSend(const char* line) override {
    drain();
    write(line, true);
    return true;
  }
  uint32_t rxCount() const override {
    uint32_t n = 0;
    for (const auto& b : in_)
      if (arrived(b.at)) n += (uint32_t)b.text.size();
    return n;
  }
  int transact(const char* line, const char* needle, uint32_t timeoutMs, char* reply, size_t size) override {
    drain();
    write(line, true);
    std::string got;
    const uint32_t end = now + timeoutMs;
    int i = next(end, false);
    if (i < 0) {
      now = end;
    } else if (needle) {
      for (;;) {
        take(i, got);
        if (got.find(needle) != std::string::npos) break;
        i = next(end, false);
        if (i < 0) { now = end; break; }
      }
    } else {
      for (;;) {
        take(i, got);
        i = next(now + TRANSACT_QUIET_MS, true);
        if (i < 0) { now += TRANSACT_QUIET_MS; break; }
      }
    }
    if (!reply || size == 0) return 0;
    const size_t n = std::min(got.size(), size - 1);
    memcpy(reply, got.data(), n);
    reply[n] = '\0';
    return (int)n;
  }
  int expect(const char* line, const char* const* tokens, int n, uint32_t timeoutMs) override {
    if (line) {
      drain();
      write(line, true);
    }
    std::string got;
    const uint32_t end = now + timeoutMs;
    for (;;) {
      const int i = next(end, false);
      if (i < 0) { now = end; return -1; }
      take(i, got);
      for (int k = 0; k < n; k++)
        if (got.find(tokens[k]) != std::string::npos) return k;
    }
  }
  int collect(char* buf, size_t size, uint32_t quietMs, uint32_t maxMs) override {
    if (onCollect) onCollect();
    const uint32_t start = now;
    int bytes = 0;
    for (;;) {
      const uint32_t quietEnd = now + quietMs, capEnd = start + maxMs;
      const bool capFirst = (int32_t)(capEnd - quietEnd) < 0;
      const uint32_t end = capFirst ? capEnd : quietEnd;
      const int i = next(end, !capFirst);
      if (i < 0) {
        if ((int32_t)(end - now) > 0) now = end;
        return bytes;
      }
      std::string got;
      take(i, got);
      bytes += (int)got.size();
      if (buf && size > 0) {
        const size_t have = strlen(buf);
        const size_t room = have + 1 < size ? size - 1 - have : 0;
        const size_t k = std::min(room, got.size());
        memcpy(buf + have, got.data(), k);
        buf[have + k] = '\0';
      }
    }
  }
  int transactChunks(const char* line, uint32_t timeoutMs, void (*feed)(void* ctx, const char* b, size_t n), void* ctx,
                     uint32_t quietMs = fanlogic::CHUNK_QUIET_MS) override {
    drain();
    write(line, true);
    int total = 0;
    int i = next(now + timeoutMs, false);
    if (i < 0) {
      now += timeoutMs;
      return 0;
    }
    for (;;) {
      std::string got;
      take(i, got);
      feed(ctx, got.data(), got.size());
      total += (int)got.size();
      i = next(now + quietMs, true);   // a gap >= quietMs ends the listing
      if (i < 0) {
        now += quietMs;
        return total;
      }
    }
  }

 private:
  struct Bytes {
    uint32_t at;
    std::string text;
    bool read;
  };
  std::vector<Bytes> in_;   // kept in time order
  std::string lagReply_;    // playLagMs: the PlayInfo reply from before the last t ...
  uint32_t lagUntil_ = 0;   // ... given until then

  bool arrived(uint32_t at) const { return (int32_t)(now - at) >= 0; }
  void arrive(uint32_t afterMs, const std::string& text) {
    if (silent || text.empty()) return;
    const uint32_t at = now + afterMs;
    auto it = in_.begin();
    while (it != in_.end() && (int32_t)(it->at - at) <= 0) ++it;
    in_.insert(it, Bytes{at, text, false});
  }
  void drain() {
    for (auto& b : in_)
      if (arrived(b.at)) b.read = true;
  }
  // The first unread bytes that arrive by `end` (strict: before it).
  int next(uint32_t end, bool strict) const {
    for (size_t i = 0; i < in_.size(); i++) {
      if (in_[i].read) continue;
      const int32_t d = (int32_t)(in_[i].at - end);
      return (strict ? d < 0 : d <= 0) ? (int)i : -1;
    }
    return -1;
  }
  void take(int i, std::string& got) {
    in_[(size_t)i].read = true;
    if (!arrived(in_[(size_t)i].at)) now = in_[(size_t)i].at;
    got += in_[(size_t)i].text;
  }
  void setLoop(const char* word) {
    const size_t a = setting.find(' ');
    const size_t b = a == std::string::npos ? a : setting.find(' ', a + 1);
    const size_t c = b == std::string::npos ? b : setting.find(' ', b + 1);
    if (c != std::string::npos) setting = setting.substr(0, b + 1) + word + setting.substr(c);
  }
  static int popFront(std::deque<int>& q, int empty) {
    if (q.empty()) return empty;
    const int v = q.front();
    q.pop_front();
    return v;
  }
  void write(const char* line, bool drained) {
    const std::string l = line ? line : "";
    sent.push_back(Sent{l, now, drained});
    if (l.compare(0, 2, "t ") == 0) {
      const int r = popFront(tReply, (int)T_REPLY_MS);
      const int z = popFront(tNoise, -1);
      if (r >= 0) arrive((uint32_t)r, PLAY_REPLY);
      if (z >= 0) arrive((uint32_t)z, NOISE);
      if (followPlays) {
        std::string name = l.substr(2);
        while (!name.empty() && (name.back() == '\n' || name.back() == '\r')) name.pop_back();
        lagReply_ = playinfo;
        lagUntil_ = now + playLagMs;
        playinfo = "PlayInfo \"" + name + "\" playing 0 20\n";
      }
    } else if (l == "get_setting\n") {
      arrive(SETTING_REPLY_MS, setting);
    } else if (l == "get_playinfo\n") {
      if (!playinfoSilent) {
        std::string reply = playinfo;
        if (!playinfoNext.empty()) {
          reply = playinfoNext.front();
          playinfoNext.pop_front();
        } else if (playLagMs > 0 && (int32_t)(now - lagUntil_) < 0) {
          reply = lagReply_;
        }
        arrive(PLAYINFO_REPLY_MS, reply);
      }
    } else if (l == "s\n") {
      arrive(LISTING_REPLY_MS, listing);
      arrive(LISTING_REPLY_MS + listingGapMs, listingLate);
    } else if (l == "i\n") {
      setLoop("one");
    } else if (l == "j\n") {
      setLoop("all");
    } else if (l.compare(0, 2, "m ") == 0 && l.size() > 2) {   // "setting <ble> <loop> <brightness> <volume> ..."
      size_t at = setting.find(' ');
      for (int i = 0; i < 3 && at != std::string::npos; i++) at = setting.find(' ', at + 1);
      if (at != std::string::npos && at + 1 < setting.size()) setting[at + 1] = l[2];
    }
    if (onSend) onSend(l);
  }
};

#endif
