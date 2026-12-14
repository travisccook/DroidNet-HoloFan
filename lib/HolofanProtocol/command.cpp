#include "command.h"
#include <string.h>
#include <stdio.h>

namespace holofan {

bool parseCommand(const char* line, Cmd& out) {
  if (!line || strncmp(line, "#HLF", 4) != 0) return false;
  const char* p = line + 4;
  if (*p == '\0') return false;
  char a = *p;
  const char* rest = p + 1;
  // Every command runs to the end of the line: nothing may follow it, and a
  // number is digits only (no sign, space or other text).
  const bool bare = rest[0] == '\0';                   // no argument
  const bool one = rest[0] != '\0' && rest[1] == '\0';  // exactly one character
  switch (a) {
    case '1': if (!bare) return false; out = {CmdType::POWER_ON, 0}; return true;
    case '0': if (!bare) return false; out = {CmdType::POWER_OFF, 0}; return true;
    case 'P': if (!bare) return false; out = {CmdType::PAUSE, 0}; return true;
    case 'N': if (!bare) return false; out = {CmdType::NEXT, 0}; return true;
    case 'R': if (!bare) return false; out = {CmdType::PREV, 0}; return true;
    case 'M': if (!bare) return false; out = {CmdType::MUTE, 0}; return true;
    case 'U': if (!bare) return false; out = {CmdType::UNMUTE, 0}; return true;
    case 'C': if (!bare) return false; out = {CmdType::CATALOG_REFRESH, 0}; return true;
    case 'D': if (!bare) return false; out = {CmdType::CATALOG_DUMP, 0}; return true;
    case 'S': if (!bare) return false; out = {CmdType::STATUS, 0}; return true;
    case 'Q': if (!bare) return false; out = {CmdType::DIAG, 0}; return true;
    case 'G': {                                       // #HLFG<n>: one to three digits, n >= 1, nothing after
      int n = 0, digits = 0;
      const char* q = rest;
      for (; *q >= '0' && *q <= '9' && digits < 3; q++, digits++) n = n * 10 + (*q - '0');
      if (digits == 0 || *q != '\0' || n < 1) return false;
      out = {CmdType::PLAY_INDEX, n};
      return true;
    }
    case 'T': {                                       // #HLFT<NN>: one or two digits, nothing after
      if (rest[0] < '0' || rest[0] > '9') return false;
      int n = rest[0] - '0';
      const char* q = rest + 1;
      if (*q >= '0' && *q <= '9') n = n * 10 + (*q++ - '0');
      if (*q != '\0') return false;
      out = {CmdType::PLAY_SLOT, n};
      return true;
    }
    case 'Y': {                                       // #HLFY<r><seconds>: r 0|1|2, 10-300 s, nothing after
      if (rest[0] < '0' || rest[0] > '2') return false;
      int s = 0, digits = 0;
      const char* q = rest + 1;
      for (; *q >= '0' && *q <= '9' && digits < 4; q++, digits++) s = s * 10 + (*q - '0');
      if (digits == 0 || *q != '\0' || s < 10 || s > 300) return false;
      out = {CmdType::LOUD_TEST, (rest[0] - '0') * 1000 + s};
      return true;
    }
    case 'E': {                                       // #HLFE<lo><hi><seconds>: levels 3-7, lo <= hi, 10-300 s
      if (rest[0] < '3' || rest[0] > '7' || rest[1] < '3' || rest[1] > '7' || rest[0] > rest[1]) return false;
      int s = 0, digits = 0;
      const char* q = rest + 2;
      for (; *q >= '0' && *q <= '9' && digits < 4; q++, digits++) s = s * 10 + (*q - '0');
      if (digits < 2 || *q != '\0' || s < 10 || s > 300) return false;
      out = {CmdType::SAG_METER, (rest[0] - '0') * 10000 + (rest[1] - '0') * 1000 + s};
      return true;
    }
    case 'J': {                                       // #HLFJ<lo><hi><dBm>: levels 3-7, lo <= hi, 02-20 dBm
      if (rest[0] < '3' || rest[0] > '7' || rest[1] < '3' || rest[1] > '7' || rest[0] > rest[1]) return false;
      if (rest[2] < '0' || rest[2] > '9' || rest[3] < '0' || rest[3] > '9' || rest[4] != '\0') return false;
      int dbm = (rest[2] - '0') * 10 + (rest[3] - '0');
      if (dbm < 2 || dbm > 20) return false;
      out = {CmdType::TX_PROBE, (rest[0] - '0') * 10000 + (rest[1] - '0') * 1000 + dbm};
      return true;
    }
    case 'A':                                         // #HLFA<0|1>: Bluetooth off / on
      if ((rest[0] != '0' && rest[0] != '1') || rest[1] != '\0') return false;
      out = {CmdType::BLUETOOTH, rest[0] - '0'};
      return true;
    case 'K': {                                       // #HLFK<ss>: two digits, 00 or 02-25
      if (rest[0] < '0' || rest[0] > '9' || rest[1] < '0' || rest[1] > '9' || rest[2] != '\0') return false;
      int n = (rest[0] - '0') * 10 + (rest[1] - '0');
      if (n == 1 || n > 25) return false;
      out = {CmdType::HEARTBEAT, n};
      return true;
    }
    case 'O': {                                       // #HLFO<dd>: two digits, 00 or 02-20
      if (rest[0] < '0' || rest[0] > '9' || rest[1] < '0' || rest[1] > '9' || rest[2] != '\0') return false;
      int n = (rest[0] - '0') * 10 + (rest[1] - '0');
      if (n == 1 || n > 20) return false;
      out = {CmdType::TX_POWER, n};
      return true;
    }
    case 'B':                                         // #HLFB<1-3>: one digit
      if (!one || rest[0] < '1' || rest[0] > '3') return false;
      out = {CmdType::BRIGHTNESS, rest[0] - '0'};
      return true;
    case 'V':                                         // #HLFV<1-3>: one digit
      if (!one || rest[0] < '1' || rest[0] > '3') return false;
      out = {CmdType::VOLUME, rest[0] - '0'};
      return true;
    case 'L':                                         // #HLFL<O|A>
      if (!one || (rest[0] != 'A' && rest[0] != 'O')) return false;
      out = {CmdType::LOOP, rest[0] == 'A' ? 1 : 0};
      return true;
    case 'W':                                         // #HLFW<1|0>
      if (!one || (rest[0] != '1' && rest[0] != '0')) return false;
      out = {CmdType::SWITCHER, rest[0] - '0'};
      return true;
    default:
      return false;
  }
}

static const char* playStr(Play p) {
  switch (p) {
    case Play::PLAYING: return "ing"; case Play::IDLE: return "idle"; case Play::UNKNOWN: return "?";
  }
  return "?";
}

int formatStatus(const Status& s, char* out, size_t outSize) {
  char list[8] = "-";   // "<pos>/<n>" while a list plays (at most "255/255"), else "-"
  if (s.listPos >= 1 && s.listCount >= 1) snprintf(list, sizeof(list), "%u/%u", (unsigned)s.listPos, (unsigned)s.listCount);
  int n = snprintf(out, outSize,
    "#HL:FAN st=%s idx=%d name=%s play=%s prog=%d total=%d br=%d vol=%d loop=%s sw=%s err=%s list=%s",
    s.state == FanState::READY ? "READY" : "NOMCU", s.fileIndex,
    s.fileName[0] ? s.fileName : "-", playStr(s.play),
    s.progress, s.total, s.brightness, s.volume,
    s.loopAll ? "all" : "one", s.switcher < 0 ? "?" : (s.switcher ? "on" : "off"), s.err, list);
  return (n < 0 || (size_t)n >= outSize) ? -1 : n;
}

int formatCatalog(const Catalog& c, char* out, size_t outSize) {
  if (outSize == 0) return 0;
  size_t limit = outSize - 1 < REPLY_MAX ? outSize - 1 : REPLY_MAX;
  int n = snprintf(out, outSize, "#HL:FANDCIM n=%d", c.count);
  if (n < 0 || (size_t)n > limit) { out[0] = '\0'; return 0; }
  for (int i = 0; i < c.count; ++i) {
    char item[CLIP_NAME_MAX + 16];
    int m = snprintf(item, sizeof(item), " %d=%s", i + 1, c.entries[i].name);
    if (m < 0 || (size_t)(n + m) > limit) break;
    memcpy(out + n, item, (size_t)m + 1);
    n += m;
  }
  return n;
}

void CatalogLine::add(const char* name) {
  count_++;
  if (full_ || !name) return;
  const size_t room = sizeof(names_) - len_;
  const int m = snprintf(names_ + len_, room, " %d=%s", count_, name);
  if (m < 0 || (size_t)m >= room) {     // the shortest head leaves no room for it, so no longer one will
    names_[len_] = '\0';
    full_ = true;
    return;
  }
  len_ += (size_t)m;
}

int CatalogLine::format(char* out, size_t outSize) const {
  if (outSize == 0) return 0;
  const size_t limit = outSize - 1 < REPLY_MAX ? outSize - 1 : REPLY_MAX;
  const int h = snprintf(out, outSize, "#HL:FANDCIM n=%d", count_);
  if (h < 0 || (size_t)h > limit) { out[0] = '\0'; return 0; }
  size_t keep = len_;
  if ((size_t)h + keep > limit) {       // a wider n= or a smaller out: whole entries only
    keep = limit - (size_t)h;
    while (keep > 0 && names_[keep] != ' ') keep--;   // names hold no space (isClipName): ' ' starts an entry
  }
  memcpy(out + h, names_, keep);
  out[(size_t)h + keep] = '\0';
  return h + (int)keep;
}

} // namespace holofan
