// The player's name in the game's menu font codes. See name_text.hpp.
#include "name_text.hpp"

namespace kh2coop {

namespace {
constexpr std::size_t kMenuNameFullCodes = 128;  // the longest name the menus handle (the callers keep 48)
// The menu font: A-Z 0x2E.., a-z 0x9A.., digits 0x90.., space 0x01, '.' 0x4F, '!' 0x48, '?' 0x49, ':' 0x52, '\'' 0xEC
// (name_tags.cpp Encode, link_menu.cpp GlyphOf).
std::uint8_t CodeOf(char c) {
  if (c >= 'A' && c <= 'Z') return static_cast<std::uint8_t>(0x2E + (c - 'A'));
  if (c >= 'a' && c <= 'z') return static_cast<std::uint8_t>(0x9A + (c - 'a'));
  if (c >= '0' && c <= '9') return static_cast<std::uint8_t>(0x90 + (c - '0'));
  switch (c) {
    case '.': return 0x4F;
    case '!': return 0x48;
    case '?': return 0x49;
    case ':': return 0x52;
    case '\'': return 0xEC;
    default: return 0;
  }
}

// Bytes of the UTF-8 sequence that starts with `lead` (1 for ASCII and for a stray byte).
std::size_t SequenceLength(unsigned char lead) {
  if (lead >= 0xF0) return 4;
  if (lead >= 0xE0) return 3;
  if (lead >= 0xC0) return 2;
  return 1;
}

// Moves past one UTF-8 sequence without running over the end of the string.
const char* Skip(const char* p) {
  std::size_t n = SequenceLength(static_cast<unsigned char>(*p));
  ++p;
  while (--n > 0 && (static_cast<unsigned char>(*p) & 0xC0) == 0x80) ++p;
  return p;
}
}  // namespace

std::size_t EncodeMenuName(const char* utf8, std::uint8_t* out, std::size_t cap, std::size_t maxLetters) {
  if (!out || cap == 0) return 0;
  out[0] = 0;
  if (!utf8) return 0;
  const std::size_t room = maxLetters != 0 && maxLetters < cap - 1 ? maxLetters : cap - 1;
  std::size_t n = 0;
  bool gap = false;
  for (const char* p = utf8; *p != '\0';) {
    const char c = *p;
    if (static_cast<unsigned char>(c) >= 0x80) {
      p = Skip(p);
      continue;
    }
    ++p;
    if (c == ' ' || c == '\t') {
      gap = n > 0;  // leading spaces are dropped
      continue;
    }
    const std::uint8_t code = CodeOf(c);
    if (code == 0) continue;
    if (gap) {
      if (n + 1 >= room) break;  // the space would be the last code: nothing after it fits
      out[n++] = 0x01;
      gap = false;
    }
    if (n >= room) break;
    out[n++] = code;
  }
  while (n > 0 && out[n - 1] == 0x01) --n;
  out[n] = 0;
  return n;
}

std::size_t CountNameCharacters(const char* utf8) {
  std::size_t count = 0;
  if (!utf8) return 0;
  for (const char* p = utf8; *p != '\0'; ++count) p = Skip(p);
  return count;
}

std::size_t MenuNameCodeWidth(std::uint8_t code) {
  if (code == 0x01) return 7;                                   // space
  if (code >= 0x2E && code <= 0x47) {                           // A-Z
    switch (code - 0x2E) {
      case 22: return 18;                                       // W
      case 12: return 17;                                       // M
      case 8: return 6;                                         // I
      case 9: return 12;                                        // J
      default: return 15;
    }
  }
  if (code >= 0x9A && code <= 0xB3) {                           // a-z
    switch (code - 0x9A) {
      case 8: case 9: case 11: return 6;                        // i j l
      case 5: case 17: case 19: return 9;                       // f r t
      case 12: case 22: return 17;                              // m w
      default: return 12;
    }
  }
  if (code >= 0x90 && code <= 0x99) return code == 0x91 ? 9 : 14;  // digits
  switch (code) {
    case 0x4F: case 0x48: case 0x52: case 0xEC: return 6;       // . ! : '
    case 0x49: return 12;                                       // ?
    default: return 18;
  }
}

std::size_t MenuNameWidth(const std::uint8_t* codes) {
  std::size_t width = 0;
  for (; codes && *codes; ++codes) width += MenuNameCodeWidth(*codes);
  return width;
}

std::size_t FitMenuNameWidth(std::uint8_t* codes, std::size_t maxWidth) {
  std::size_t n = 0, width = 0;
  while (codes[n] != 0 && width + MenuNameCodeWidth(codes[n]) <= maxWidth) width += MenuNameCodeWidth(codes[n++]);
  while (n > 0 && codes[n - 1] == 0x01) --n;
  codes[n] = 0;
  return n;
}

std::size_t MenuNameToText(const std::uint8_t* codes, char* out, std::size_t cap) {
  if (!out || cap == 0) return 0;
  std::size_t n = 0;
  for (; codes && *codes && n + 1 < cap; ++codes) {
    const std::uint8_t c = *codes;
    char ch = '#';
    if (c >= 0x2E && c <= 0x47) ch = static_cast<char>('A' + (c - 0x2E));
    else if (c >= 0x9A && c <= 0xB3) ch = static_cast<char>('a' + (c - 0x9A));
    else if (c >= 0x90 && c <= 0x99) ch = static_cast<char>('0' + (c - 0x90));
    else if (c == 0x01) ch = ' ';
    else if (c == 0x4F) ch = '.';
    else if (c == 0x48) ch = '!';
    else if (c == 0x49) ch = '?';
    else if (c == 0x52) ch = ':';
    else if (c == 0xEC) ch = '\'';
    out[n++] = ch;
  }
  out[n] = 0;
  return n;
}

std::size_t CutMenuName(const char* utf8, std::uint8_t* out, std::size_t cap, std::size_t maxLetters, std::size_t maxWidth) {
  if (!out || cap == 0) return 0;
  std::uint8_t full[kMenuNameFullCodes];
  const std::size_t total = EncodeMenuName(utf8, full, sizeof full, 0);
  const std::size_t room = maxLetters != 0 ? maxLetters : total;
  // the ending: a space and 1-2 digits after at least one more code (' 2', ' 12'); anything else is cut as before
  std::size_t ending = 0;
  if (total >= 3) {
    std::size_t digits = 0;
    while (digits < total && digits < 3 && full[total - 1 - digits] >= 0x90 && full[total - 1 - digits] <= 0x99) ++digits;
    if (digits >= 1 && digits <= 2 && total > digits + 1 && full[total - 1 - digits] == 0x01) ending = digits + 1;
  }
  std::uint8_t cutName[kMenuNameFullCodes];
  std::size_t n = 0;
  if (ending != 0 && ending < room) {
    const std::size_t endWidth = MenuNameWidth(full + total - ending);
    const std::size_t headLetters = room - ending;
    std::size_t headWidth = 0;
    if (maxWidth == 0) headWidth = ~static_cast<std::size_t>(0);
    else if (maxWidth > endWidth) headWidth = maxWidth - endWidth;
    if (headWidth != 0) {
      const std::size_t head = total - ending;
      std::size_t keep = head < headLetters ? head : headLetters;
      std::size_t width = 0, k = 0;
      while (k < keep && width + MenuNameCodeWidth(full[k]) <= headWidth) width += MenuNameCodeWidth(full[k++]);
      while (k > 0 && full[k - 1] == 0x01) --k;
      if (k > 0) {
        for (std::size_t i = 0; i < k; ++i) cutName[n++] = full[i];
        for (std::size_t i = 0; i < ending; ++i) cutName[n++] = full[total - ending + i];
      }
    }
  }
  if (n == 0) {  // no ending, or no room for it beside at least one letter: the plain cut
    n = total < room ? total : room;
    for (std::size_t i = 0; i < n; ++i) cutName[i] = full[i];
    while (n > 0 && cutName[n - 1] == 0x01) --n;
    cutName[n] = 0;
    if (maxWidth != 0) n = FitMenuNameWidth(cutName, maxWidth);
  }
  cutName[n] = 0;
  if (n > cap - 1) n = cap - 1;
  for (std::size_t i = 0; i < n; ++i) out[i] = cutName[i];
  out[n] = 0;
  return n;
}

bool MenuNameUsable(std::size_t showable, std::size_t original) {
  return showable >= 2 && showable * 2 >= original;
}

}  // namespace kh2coop
