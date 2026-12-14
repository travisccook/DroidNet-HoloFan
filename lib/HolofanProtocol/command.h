#ifndef HOLOFAN_COMMAND_H
#define HOLOFAN_COMMAND_H
#include "HolofanStatus.h"

namespace holofan {

enum class CmdType {
  NONE, POWER_ON, POWER_OFF, PLAY_INDEX, PAUSE, NEXT, PREV,
  BRIGHTNESS, VOLUME, MUTE, UNMUTE, LOOP, SWITCHER,
  CATALOG_REFRESH, CATALOG_DUMP, STATUS,
  DIAG,             // #HLFQ: MCU link diagnostics (query)
  PLAY_SLOT,        // #HLFT<NN>: play the clip named NN-... / NN_... (0.9.3)
  LOUD_TEST,        // #HLFY<r><s>: bench: volume 3 for s seconds, radio on (r=1) / off (r=0) / receive only (r=2); param r*1000+s
  SAG_METER,        // #HLFE<lo><hi><s>: bench: brownout comparator levels lo..hi as a sag meter for s seconds; param lo*10000+hi*1000+s
  TX_PROBE,         // #HLFJ<lo><hi><dBm>: bench: dip per probe frame at levels lo..hi, TX power dBm; param lo*10000+hi*1000+dBm
  HEARTBEAT,        // #HLFK<ss>: bench: mesh heartbeat period ss seconds (2-25), 0 = default
  BLUETOOTH,        // #HLFA<0|1>: the MCU's Bluetooth off (default since 0.9.9) / on; saved
  TX_POWER,         // #HLFO<dd>: mesh TX power dd dBm (2-20), 0 = default (8); saved (0.9.10)
  LIST_START        // 0.9.22: carries a clip list's start through the MCU queue; param = the mailbox generation.
                    // parseCommand never returns it (#HLFH is read by parseListStart, ClipList.h)
};

struct Cmd {
  CmdType type = CmdType::NONE;
  int param = 0;   // PLAY_INDEX: 1-based index; PLAY_SLOT: NN 0..99; BRIGHTNESS/VOLUME: level; LOOP: 0=one/1=all; SWITCHER: 0/1
  Cmd() = default;
  Cmd(CmdType t, int p) : type(t), param(p) {}
};

// Parse a "#HLF<action>[param]" line into a Cmd. Returns false on unknown/invalid.
// The whole line must be the command: text after it, or a number that is not
// plain digits ("#HLFV3x", "#HLFV 2", "#HLFV+2", "#HLFPx"), is invalid.
bool parseCommand(const char* line, Cmd& out);

// Longest reply that fits one mesh command with the |CRC suffix.
constexpr size_t REPLY_MAX = 187;

// "#HL:FAN st=READY|NOMCU idx=.. name=.. play=.. prog=.. total=.. br=.. vol=.. loop=.. sw=.. err=..".
// Returns the length, or -1 if it did not fit.
int formatStatus(const Status& s, char* out, size_t outSize);

// "#HL:FANDCIM n=<count> 1=<name> 2=<name> ...". n is always the full count;
// entries that would push the line past REPLY_MAX chars (or outSize) are left
// out. Returns the length.
int formatCatalog(const Catalog& c, char* out, size_t outSize);

// #HLFD (0.9.23): "#HL:FANDCIM n=<count> 1=<name> 2=<name> ...", built while
// the "s" listing streams in, one name at a time in listing order, so no
// list of names is kept. n counts every name added (no cap); the names
// follow from 1 on while the whole line fits one mesh command (REPLY_MAX)
// and the rest are left off the end, whole: the line formatCatalog gave.
class CatalogLine {
 public:
  void add(const char* name);                         // a clip name (isClipName: no space in it)
  int  count() const { return count_; }
  // The line into out, cut to outSize - 1 when that is under REPLY_MAX.
  // Returns its length; 0 (and "") if even "#HL:FANDCIM n=<count>" does not fit.
  int  format(char* out, size_t outSize) const;
  static void addThunk(void* ctx, const char* name) { static_cast<CatalogLine*>(ctx)->add(name); }

 private:
  static constexpr size_t HEAD_MIN = 15;              // "#HL:FANDCIM n=0"
  char   names_[REPLY_MAX - HEAD_MIN + 1] = {0};      // " 1=<name> 2=<name> ..."
  size_t len_ = 0;
  int    count_ = 0;
  bool   full_ = false;                               // a name did not fit: no later one is added
};

} // namespace holofan
#endif
