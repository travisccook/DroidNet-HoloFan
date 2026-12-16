// The text protocol between the fan's ESP32-C2 and its LED/SD MCU over UART1
// (docs/HOW_IT_WORKS.md, confirmed on hardware): one "<cmd>[ <arg>...]\n" line out, raw text back.
// Pure C++: no ESP-IDF headers, so the native env tests it.
#ifndef FAN_MCU_PROTO_H
#define FAN_MCU_PROTO_H
#include <stddef.h>
#include <stdint.h>
#include "HolofanStatus.h"

namespace fanlogic {

// Longest line we ever build ("t <63-char name>\n" is 66).
constexpr size_t MCU_LINE_MAX = 96;

// Build "<cmd>[ <arg>...]\n" into out. Returns the length, or -1 if refused:
//   - cmd empty, not starting with a lower-case letter, or not only
//     lower-case letters, digits and '_' (md5);
//   - cmd starts with 'v' (the MCU's SD-card FORMAT command: never sent);
//   - an arg is empty or has a byte outside 0x21..0x7E (NUL, CR, LF, space,
//     control or non-ASCII would break the framing);
//   - it does not fit out (or MCU_LINE_MAX).
int buildLine(const char* cmd, const char* const* args, int argc, char* out, size_t outSize);

// The MCU's volumes are 1 to 3 ("m <v>"; there is no 0). It powers up at 3.
constexpr int VOLUME_MAX = 3;
// 0.9.24: the fan starts here, not at the MCU's 3. Sound and LEDs share the
// supply: at 2 and 3 it dips and the picture skips (docs/TODO.md).
constexpr int VOLUME_START = 1;

// Raw MCU lines that may be sent from the mesh debug command (#HLFX): only
// commands that cannot change or erase the SD card (never v, u, w, y).
bool rawMeshAllowed(const char* cmd);

// A raw line ("<cmd> [args]", as typed) fits the MCU task's raw-line queue
// (MCU_LINE_MAX - 1 characters): a longer one is refused, never cut.
bool rawLineFits(const char* line);

// A whole #HLFX line ("<cmd> [args]", leading spaces skipped): it fits
// (rawLineFits, leading spaces included), cmd passes rawMeshAllowed, and the
// volume command only as "m <1..VOLUME_MAX>".
bool rawMeshLineAllowed(const char* line);

// A raw line ("<cmd> [args]") that may change the MCU's settings or clip:
// everything except the queries get_setting, get_playinfo, s and md5
// (0.9.8: only these keep FanController's UNPROMPTED baseline).
bool rawLineMayChange(const char* line);

// Unsolicited MCU output worth showing (0.9.2): complete "mculog:" lines,
// assembled as bytes arrive (CR dropped, LF ends a line, bytes outside
// 0x20..0x7E and '^' shown as '.', lines cut at MAX_CHARS). Other lines
// (replies, file lists, binary) are dropped. Up to QUEUE lines wait; more
// are counted in dropped(). Not thread-safe: feed and take under one lock.
class McuLogLines {
 public:
  static constexpr size_t MAX_CHARS = 64;
  static constexpr int QUEUE = 4;
  void feed(const uint8_t* b, size_t n);
  bool take(char* out, size_t size);     // the oldest waiting line
  uint32_t dropped() const { return dropped_; }

 private:
  char cur_[MAX_CHARS + 1] = {0};
  size_t len_ = 0;
  char q_[QUEUE][MAX_CHARS + 1] = {{0}};
  int head_ = 0, count_ = 0;
  uint32_t dropped_ = 0;
};

// A clip line's slot: NN when line starts with NN- or NN_ (exactly two
// digits) and isClipName(line), else -1. The one rule #HLFT and #HLFH use.
int clipLineSlot(const char* line);

// #HLFT<NN> (0.9.3): the first clip name in the MCU's "s" listing that starts
// with NN- or NN_ (exactly two digits) and isClipName, fed in pieces as the
// listing arrives (lines end at LF or CR; finish() takes a last line
// without one). No buffer for the whole listing is needed.
class SlotFinder {
 public:
  explicit SlotFinder(int slot) : slot_(slot) {}
  // 0.9.8: find exactly this name instead (the restore after a clip lease).
  explicit SlotFinder(const char* exact) : slot_(-1), exact_(exact) {}
  void feed(const char* b, size_t n);
  void finish();
  // 0.9.23: forget what was read, so a second read (after a gap in the
  // listing) starts again from its first line.
  void restart();
  bool found() const { return found_; }
  const char* name() const { return name_; }
  // 0.9.23: the found name's place among the listing's clip names
  // (isClipName), 1-based; 0 when nothing was found (or the exact name found
  // is no clip name). #HLFS idx=.
  int position() const { return pos_; }
  // 0.9.23: the first clip name read ("" before one), the found one at the
  // latest: FanController tells by it a read that began at the listing's
  // first clip from one that began with the rest of an earlier listing. That
  // name read again is the next listing's start (a card's clip names are
  // unique): nothing after it is looked at.
  const char* first() const { return first_; }
  // 0.9.23 (review 2026-12, third): finish() took a last line that no line
  // end closed: the read ended inside a line (at a pause, say), so its last
  // piece may be part of a longer line. Only of the bytes looked at: nothing
  // after the found name is.
  bool endedMidLine() const { return midLine_; }
  static void feedThunk(void* ctx, const char* b, size_t n) { static_cast<SlotFinder*>(ctx)->feed(b, n); }

 private:
  void endLine();
  int slot_;
  const char* exact_ = nullptr;
  char cur_[holofan::CLIP_NAME_MAX + 1] = {0};
  size_t len_ = 0;
  bool over_ = false;                  // the line is longer than a clip name may be
  char name_[holofan::CLIP_NAME_MAX + 1] = {0};
  bool found_ = false;
  int seen_ = 0;                       // clip names read so far, the found one included
  int pos_ = 0;
  char first_[holofan::CLIP_NAME_MAX + 1] = {0};
  bool done_ = false;                  // first_ came again: the next listing
  bool midLine_ = false;               // finish() found a line without its end
};

// #HLFG<n> and the catalog refresh (0.9.23): the clip names (isClipName) of
// a streamed "s" listing, in listing order, read as SlotFinder reads lines
// (LF or CR ends one; finish() takes a last line without one; a line longer
// than a clip name is skipped whole). It counts them, keeps the nth when
// nth >= 1, finds the 1-based position of `want` when given (its first
// match), and hands every name to `sink` when given (#HLFD's line). No other
// name is kept, so a listing of any length needs no buffer and no cap.
class IndexFinder {
 public:
  using Sink = void (*)(void* ctx, const char* name);
  explicit IndexFinder(int nth, const char* want = nullptr, Sink sink = nullptr, void* sinkCtx = nullptr)
      : nth_(nth), want_(want), sink_(sink), sinkCtx_(sinkCtx) {}
  void feed(const char* b, size_t n);
  void finish();
  // Forget what was read: a second read counts from the first name again
  // (a sink would be handed the names again).
  void restart();
  int  count() const { return count_; }
  bool found() const { return found_; }             // the nth name was read
  const char* name() const { return name_; }        // the nth name, "" until found
  int  position() const { return pos_; }            // want's position, 0 = not listed
  // 0.9.23: the first clip name read, "" before one; read again, it is the
  // next listing's start, and nothing after it is counted (as SlotFinder).
  const char* first() const { return first_; }
  // 0.9.23: finish() took a last line that no line end closed (as SlotFinder).
  bool endedMidLine() const { return midLine_; }
  static void feedThunk(void* ctx, const char* b, size_t n) { static_cast<IndexFinder*>(ctx)->feed(b, n); }

 private:
  void endLine();
  int nth_;
  const char* want_;
  Sink sink_;
  void* sinkCtx_;
  char cur_[holofan::CLIP_NAME_MAX + 1] = {0};
  size_t len_ = 0;
  bool over_ = false;                  // the line is longer than a clip name may be
  char name_[holofan::CLIP_NAME_MAX + 1] = {0};
  bool found_ = false;
  int count_ = 0;
  int pos_ = 0;
  char first_[holofan::CLIP_NAME_MAX + 1] = {0};
  bool done_ = false;                  // first_ came again: the next listing
  bool midLine_ = false;               // finish() found a line without its end
};

// #HLFH (0.9.22): SlotFinder's rule for every distinct slot of a list at
// once, over one streamed "s" listing: per slot the first name in listing
// order (clipLineSlot), kept whole. Each name found is appended to pool with
// one NUL; when room is left the byte after it is set to 0, so the pool ends
// at an empty string or at its last byte. A slot already found is never
// replaced, so a second read (feed again after finish) adds only the slots
// still missing. A name that would run past poolSize sets full() and is not
// stored. slots holds n distinct slots (0..99) and must outlive the finder.
class SlotNames {
 public:
  SlotNames(const uint8_t* slots, int n, char* pool, size_t poolSize);   // sets pool[0] = 0
  void feed(const char* b, size_t n);
  void finish();                       // ends the last line; feed may continue (the second read)
  bool found(uint8_t slot) const;
  int  missing() const;                // slots still without a name
  bool full() const { return full_; }  // a name did not fit: the list is refused why=names
  static void feedThunk(void* ctx, const char* b, size_t n) { static_cast<SlotNames*>(ctx)->feed(b, n); }

 private:
  void endLine();
  bool wanted(int slot) const;
  const uint8_t* slots_;
  int n_;
  char* pool_;
  size_t poolSize_;
  size_t used_ = 0;                    // pool bytes taken, NULs included
  char cur_[holofan::CLIP_NAME_MAX + 1] = {0};
  size_t len_ = 0;
  bool over_ = false;                  // the line is longer than a clip name may be
  bool full_ = false;
  uint8_t found_[13] = {0};            // one bit per slot 0..99
};

// 0.9.29: the card's clip names by slot (clipLineSlot), from the last whole
// listing read (READY's, #HLFC's, the return to the mesh after an upload),
// so #HLFT plays without reading the card again (each read cost ~0.6 s on
// the droid, 2026-12-16). Names go in listing order, as the finders count
// them; a slot keeps the first name with its number, as SlotFinder finds it.
// Only a read that began at the card's first clip is kept (commit(true)); a
// clip lease that changed the card clears it. A name with no room left in
// the pool is not kept: #HLFT reads the card for that slot, as before.
class SlotBook {
 public:
  void clear();                                    // nothing known
  void begin();                                    // a read starts: what was known is gone
  void add(const char* name);                      // each clip name of the read, in listing order
  void commit(bool whole);                         // kept only for a read that began at the first clip
  bool valid() const { return valid_; }
  // slot's name and its place in the listing (1-based); false when unknown.
  bool find(int slot, const char** name, int* pos) const;
  static void addThunk(void* ctx, const char* name) { static_cast<SlotBook*>(ctx)->add(name); }

 private:
  static constexpr size_t POOL = 1536;             // the card's names stay under ~800 bytes (#HLFD)
  static constexpr int SLOTS = 100;
  char pool_[POOL] = {0};
  size_t used_ = 0;
  int16_t off_[SLOTS] = {0};                       // pool offset + 1; 0 = none
  int16_t pos_[SLOTS] = {0};
  int count_ = 0;
  bool filling_ = false;
  bool valid_ = false;
};

// A clip name we can put on the wire and in a mesh reply: 5..63 bytes of
// 0x21..0x7E except '^' (the mesh reply delimiter), ending in ".bin".
bool isClipName(const char* s);

// "setting <ble> <loop> <brightness> <volume> <angle> <model>" (e.g.
// "setting on all 2 3 164 F-S12"), anywhere in buf.
struct Settings {
  bool ble = false;
  bool loopAll = true;
  int  brightness = 0, volume = 0, angle = 0;
  char model[16] = {0};
};
bool parseSetting(const char* buf, Settings& out);

// "PlayInfo <name> <state> <progress> <total>" (e.g. PlayInfo "02-Name.bin"
// playing 8 24), anywhere in buf. The name may be quoted (then it runs to the
// closing quote and may hold spaces, or be empty when idle); state
// "playing" means playing, anything else means idle.
struct PlayInfo {
  char name[holofan::CLIP_NAME_MAX + 1] = {0};
  bool playing = false;
  int  progress = 0, total = 0;
};
bool parsePlayInfo(const char* buf, PlayInfo& out);

// Iterate a buffered "s" reply (the maintenance API's listing): advance p past
// the next line that passes isClipName() and copy it into out (size >=
// holofan::CLIP_NAME_MAX + 1). False when no such line is left. No count cap.
bool nextClipName(const char*& p, char* out, size_t size);

// Append n bytes of s to the bench trace in buf (`size` bytes, `len` in use,
// kept NUL-terminated). When they do not fit, the oldest bytes go (at least
// half), so the latest stay; an append longer than size / 2 keeps only its
// last size / 2 bytes. Returns the new length (always < size; 0 if size is 0).
size_t traceAppend(char* buf, size_t size, size_t len, const char* s, size_t n);

}  // namespace fanlogic
#endif
