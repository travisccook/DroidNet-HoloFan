// Clip lists (0.9.22): the #HLFH start command's grammar, the list id, each
// entry's play time and the rule for which commands end a list. Pure C++, no
// ESP-IDF headers: tested in the native env (test/test_command).
//
//   #HLFH<EE><SS><FFFF>...   start a list: EE = hundredths of a second each clip
//                            ends early (00-99), then 1 to 30 entries of a slot
//                            SS (00-99, may repeat) and its frame count FFFF
//                            (0020-9999); digits only, the whole line
//   #HLFF                    stop the list; the clip playing keeps looping
//   #HLFI                    ask what the list is doing
//
// The three are read before parseCommand, which never returns them. They are
// case-sensitive and must be the whole line after lift::normalizeLine.
#ifndef HOLOFAN_CLIP_LIST_H
#define HOLOFAN_CLIP_LIST_H
#include <stddef.h>
#include <stdint.h>
#include "command.h"

namespace holofan {

constexpr int      LIST_FAN_MAX = 30;              // entries in one list
constexpr size_t   LIST_NAMES_BYTES = 512;         // the record's pool of clip names
constexpr int      LIST_FRAMES_MIN = 20, LIST_FRAMES_MAX = 9999;
constexpr uint32_t LIST_FRAME_MS = 50, LIST_EARLY_UNIT_MS = 10;
constexpr uint16_t LIST_LAP_MAX = 65535;           // laps counted; stays at the top
constexpr uint32_t LIST_MS_MAX = 9999;             // longest ms= and late= written

struct ListRequest {
  uint32_t id;                     // listId of the text after "#HLFH"
  uint8_t  early;                  // EE, hundredths of a second
  uint8_t  count;                  // entries, 1 to LIST_FAN_MAX
  uint8_t  slot[LIST_FAN_MAX];     // SS of each entry, in line order
  uint16_t frames[LIST_FAN_MAX];   // FFFF of each entry
};

// True only for the whole #HLFH grammar over a line already normalized
// (lift::normalizeLine); then fills out, id included. False leaves out as it was.
bool parseListStart(const char* line, ListRequest& out);

// CRC-32 (zlib) of the text after "#HLFH", as received; printed as %08x.
uint32_t listId(const char* afterPrefix);

// How long an entry plays before the next one is sent:
// max(0, frames * LIST_FRAME_MS - early * LIST_EARLY_UNIT_MS).
uint32_t listPlayMs(uint16_t frames, uint8_t early);

bool isListStop(const char* line);   // exactly "#HLFF"
bool isListInfo(const char* line);   // exactly "#HLFI"

// Why a list ended: the command that ended it (its token), or what happened.
enum class ListWhy : uint8_t { NONE, HLFT, HLFG, HLFN, HLFR, HLFP, HLFLA, HLFLO, HLFW0, HLFW1, HLFB, HLFV, HLFM,
                               HLFU, HLFA, HLFK, HLFO, HLFC, HLFY, HLFE, HLFJ, HLFX, HLFF, HLFH, UPLOAD,
                               MAINTENANCE, TAKEN, NOMCU, FAILED, RESET, POWER, REFUSED };
const char* listWhyText(ListWhy w);       // "#HLFT" ... "#HLFH", "upload", ..., "refused"; NONE -> "-"

// Why a start was refused.
enum class ListRefuse : uint8_t { BUSY, NOMCU, TIMEOUT, NAMES, NOSLOT };
const char* listRefuseText(ListRefuse r); // "busy", "nomcu", "timeout", "names", "noslot"

// The end rule for a parsed #HLF command: every action ends the list with its
// token; reads (#HLFS, #HLFD, #HLFQ), the relay (#HLF1, #HLF0) and LIST_START
// give NONE: the list goes on.
ListWhy listEndFor(const Cmd& c);
bool    listEnds(const Cmd& c);           // listEndFor(c) != ListWhy::NONE
// A raw MCU line (#HLFX, or the console's mcu): HLFX when it may change the
// MCU's settings or clip (fanlogic::rawLineMayChange), else NONE.
ListWhy listEndForRaw(const char* line);

} // namespace holofan
#endif
