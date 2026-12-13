#include "ClipList.h"
#include <string.h>
#include "Crc32.h"
#include "McuProto.h"

namespace holofan {

static constexpr size_t LIST_PREFIX_LEN = 5;   // "#HLFH"
static constexpr size_t LIST_HEAD_LEN = 7;     // "#HLFH" + EE
static constexpr size_t LIST_ENTRY_LEN = 6;    // SS + FFFF

static int digits(const char* p, int n) {
  int v = 0;
  for (int i = 0; i < n; i++) v = v * 10 + (p[i] - '0');
  return v;
}

bool parseListStart(const char* line, ListRequest& out) {
  if (!line) return false;
  size_t len = 0;                                   // stop counting past the longest line
  while (line[len] && len <= REPLY_MAX) len++;
  if (len > REPLY_MAX || len < LIST_HEAD_LEN + LIST_ENTRY_LEN) return false;
  if ((len - LIST_HEAD_LEN) % LIST_ENTRY_LEN != 0) return false;
  const size_t count = (len - LIST_HEAD_LEN) / LIST_ENTRY_LEN;
  if (count > (size_t)LIST_FAN_MAX) return false;
  if (strncmp(line, "#HLFH", LIST_PREFIX_LEN) != 0) return false;
  for (size_t i = LIST_PREFIX_LEN; i < len; i++)
    if (line[i] < '0' || line[i] > '9') return false;
  const char* e = line + LIST_HEAD_LEN;
  for (size_t k = 0; k < count; k++) {
    const int f = digits(e + k * LIST_ENTRY_LEN + 2, 4);
    if (f < LIST_FRAMES_MIN || f > LIST_FRAMES_MAX) return false;
  }
  out = ListRequest{};
  out.early = (uint8_t)digits(line + LIST_PREFIX_LEN, 2);
  out.count = (uint8_t)count;
  for (size_t k = 0; k < count; k++) {
    out.slot[k] = (uint8_t)digits(e + k * LIST_ENTRY_LEN, 2);
    out.frames[k] = (uint16_t)digits(e + k * LIST_ENTRY_LEN + 2, 4);
  }
  out.id = listId(line + LIST_PREFIX_LEN);
  return true;
}

uint32_t listId(const char* afterPrefix) {
  if (!afterPrefix) return 0;
  return fanlogic::crc32Update(0, afterPrefix, strlen(afterPrefix));
}

uint32_t listPlayMs(uint16_t frames, uint8_t early) {
  const uint32_t play = (uint32_t)frames * LIST_FRAME_MS;
  const uint32_t cut = (uint32_t)early * LIST_EARLY_UNIT_MS;
  return play > cut ? play - cut : 0;
}

bool isListStop(const char* line) { return line && strcmp(line, "#HLFF") == 0; }
bool isListInfo(const char* line) { return line && strcmp(line, "#HLFI") == 0; }

const char* listWhyText(ListWhy w) {
  switch (w) {
    case ListWhy::NONE: return "-";
    case ListWhy::HLFT: return "#HLFT";
    case ListWhy::HLFG: return "#HLFG";
    case ListWhy::HLFN: return "#HLFN";
    case ListWhy::HLFR: return "#HLFR";
    case ListWhy::HLFP: return "#HLFP";
    case ListWhy::HLFLA: return "#HLFLA";
    case ListWhy::HLFLO: return "#HLFLO";
    case ListWhy::HLFW0: return "#HLFW0";
    case ListWhy::HLFW1: return "#HLFW1";
    case ListWhy::HLFB: return "#HLFB";
    case ListWhy::HLFV: return "#HLFV";
    case ListWhy::HLFM: return "#HLFM";
    case ListWhy::HLFU: return "#HLFU";
    case ListWhy::HLFA: return "#HLFA";
    case ListWhy::HLFK: return "#HLFK";
    case ListWhy::HLFO: return "#HLFO";
    case ListWhy::HLFC: return "#HLFC";
    case ListWhy::HLFY: return "#HLFY";
    case ListWhy::HLFE: return "#HLFE";
    case ListWhy::HLFJ: return "#HLFJ";
    case ListWhy::HLFX: return "#HLFX";
    case ListWhy::HLFF: return "#HLFF";
    case ListWhy::HLFH: return "#HLFH";
    case ListWhy::UPLOAD: return "upload";
    case ListWhy::MAINTENANCE: return "maintenance";
    case ListWhy::TAKEN: return "taken";
    case ListWhy::NOMCU: return "nomcu";
    case ListWhy::FAILED: return "failed";
    case ListWhy::RESET: return "reset";
    case ListWhy::POWER: return "power";
    case ListWhy::REFUSED: return "refused";
  }
  return "-";
}

const char* listRefuseText(ListRefuse r) {
  switch (r) {
    case ListRefuse::BUSY: return "busy";
    case ListRefuse::NOMCU: return "nomcu";
    case ListRefuse::TIMEOUT: return "timeout";
    case ListRefuse::NAMES: return "names";
    case ListRefuse::NOSLOT: return "noslot";
  }
  return "busy";
}

ListWhy listEndFor(const Cmd& c) {
  switch (c.type) {
    case CmdType::PLAY_SLOT: return ListWhy::HLFT;
    case CmdType::PLAY_INDEX: return ListWhy::HLFG;
    case CmdType::NEXT: return ListWhy::HLFN;
    case CmdType::PREV: return ListWhy::HLFR;
    case CmdType::PAUSE: return ListWhy::HLFP;
    case CmdType::LOOP: return c.param ? ListWhy::HLFLA : ListWhy::HLFLO;
    case CmdType::SWITCHER: return c.param ? ListWhy::HLFW1 : ListWhy::HLFW0;
    case CmdType::BRIGHTNESS: return ListWhy::HLFB;
    case CmdType::VOLUME: return ListWhy::HLFV;
    case CmdType::MUTE: return ListWhy::HLFM;
    case CmdType::UNMUTE: return ListWhy::HLFU;
    case CmdType::BLUETOOTH: return ListWhy::HLFA;
    case CmdType::HEARTBEAT: return ListWhy::HLFK;
    case CmdType::TX_POWER: return ListWhy::HLFO;
    case CmdType::CATALOG_REFRESH: return ListWhy::HLFC;
    case CmdType::LOUD_TEST: return ListWhy::HLFY;
    case CmdType::SAG_METER: return ListWhy::HLFE;
    case CmdType::TX_PROBE: return ListWhy::HLFJ;
    case CmdType::NONE:                             // reads, the relay and the list's own start: the list goes on
    case CmdType::POWER_ON:
    case CmdType::POWER_OFF:
    case CmdType::CATALOG_DUMP:
    case CmdType::STATUS:
    case CmdType::DIAG:
    case CmdType::LIST_START:
      return ListWhy::NONE;
  }
  return ListWhy::NONE;
}

bool listEnds(const Cmd& c) { return listEndFor(c) != ListWhy::NONE; }

ListWhy listEndForRaw(const char* line) {
  return fanlogic::rawLineMayChange(line) ? ListWhy::HLFX : ListWhy::NONE;
}

} // namespace holofan
