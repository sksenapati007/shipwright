#include "text/entities.h"

#include <string.h>

namespace text {

namespace {

struct Ent {
  const char* name;
  uint32_t cp;
};

// ponytail: the ~130 references that appear on text-first sites, scanned linearly; upgrade path: the full HTML5 table
// (2231 names) as a sorted flash table with bsearch if a real site shows "&something;" literally.
const Ent kEnts[] = {
    {"amp", 0x26},     {"lt", 0x3C},      {"gt", 0x3E},      {"quot", 0x22},    {"apos", 0x27},    {"nbsp", 0xA0},
    {"iexcl", 0xA1},   {"cent", 0xA2},    {"pound", 0xA3},   {"curren", 0xA4},  {"yen", 0xA5},     {"brvbar", 0xA6},
    {"sect", 0xA7},    {"uml", 0xA8},     {"copy", 0xA9},    {"ordf", 0xAA},    {"laquo", 0xAB},   {"not", 0xAC},
    {"shy", 0xAD},     {"reg", 0xAE},     {"macr", 0xAF},    {"deg", 0xB0},     {"plusmn", 0xB1},  {"sup2", 0xB2},
    {"sup3", 0xB3},    {"acute", 0xB4},   {"micro", 0xB5},   {"para", 0xB6},    {"middot", 0xB7},  {"cedil", 0xB8},
    {"sup1", 0xB9},    {"ordm", 0xBA},    {"raquo", 0xBB},   {"frac14", 0xBC},  {"frac12", 0xBD},  {"frac34", 0xBE},
    {"iquest", 0xBF},  {"Agrave", 0xC0},  {"Aacute", 0xC1},  {"Acirc", 0xC2},   {"Atilde", 0xC3},  {"Auml", 0xC4},
    {"Aring", 0xC5},   {"AElig", 0xC6},   {"Ccedil", 0xC7},  {"Egrave", 0xC8},  {"Eacute", 0xC9},  {"Ecirc", 0xCA},
    {"Euml", 0xCB},    {"Igrave", 0xCC},  {"Iacute", 0xCD},  {"Icirc", 0xCE},   {"Iuml", 0xCF},    {"ETH", 0xD0},
    {"Ntilde", 0xD1},  {"Ograve", 0xD2},  {"Oacute", 0xD3},  {"Ocirc", 0xD4},   {"Otilde", 0xD5},  {"Ouml", 0xD6},
    {"times", 0xD7},   {"Oslash", 0xD8},  {"Ugrave", 0xD9},  {"Uacute", 0xDA},  {"Ucirc", 0xDB},   {"Uuml", 0xDC},
    {"Yacute", 0xDD},  {"THORN", 0xDE},   {"szlig", 0xDF},   {"agrave", 0xE0},  {"aacute", 0xE1},  {"acirc", 0xE2},
    {"atilde", 0xE3},  {"auml", 0xE4},    {"aring", 0xE5},   {"aelig", 0xE6},   {"ccedil", 0xE7},  {"egrave", 0xE8},
    {"eacute", 0xE9},  {"ecirc", 0xEA},   {"euml", 0xEB},    {"igrave", 0xEC},  {"iacute", 0xED},  {"icirc", 0xEE},
    {"iuml", 0xEF},    {"eth", 0xF0},     {"ntilde", 0xF1},  {"ograve", 0xF2},  {"oacute", 0xF3},  {"ocirc", 0xF4},
    {"otilde", 0xF5},  {"ouml", 0xF6},    {"divide", 0xF7},  {"oslash", 0xF8},  {"ugrave", 0xF9},  {"uacute", 0xFA},
    {"ucirc", 0xFB},   {"uuml", 0xFC},    {"yacute", 0xFD},  {"thorn", 0xFE},   {"yuml", 0xFF},    {"OElig", 0x152},
    {"oelig", 0x153},  {"Scaron", 0x160}, {"scaron", 0x161}, {"Yuml", 0x178},   {"circ", 0x2C6},   {"tilde", 0x2DC},
    {"ensp", 0x2002},  {"emsp", 0x2003},  {"thinsp", 0x2009}, {"zwnj", 0x200C}, {"zwj", 0x200D},   {"ndash", 0x2013},
    {"mdash", 0x2014}, {"lsquo", 0x2018}, {"rsquo", 0x2019}, {"sbquo", 0x201A}, {"ldquo", 0x201C}, {"rdquo", 0x201D},
    {"bdquo", 0x201E}, {"dagger", 0x2020}, {"Dagger", 0x2021}, {"bull", 0x2022}, {"hellip", 0x2026}, {"permil", 0x2030},
    {"prime", 0x2032}, {"Prime", 0x2033}, {"lsaquo", 0x2039}, {"rsaquo", 0x203A}, {"euro", 0x20AC}, {"trade", 0x2122},
    {"larr", 0x2190},  {"uarr", 0x2191},  {"rarr", 0x2192},  {"darr", 0x2193},  {"harr", 0x2194},  {"minus", 0x2212},
    {"infin", 0x221E}, {"ne", 0x2260},    {"le", 0x2264},    {"ge", 0x2265},    {"check", 0x2713}, {"hearts", 0x2665},
};

const uint16_t kCp1252[32] = {0x20AC, 0x81,   0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
                              0x2039, 0x0152, 0x8D,   0x017D, 0x8F,   0x90,   0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
                              0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D,   0x017E, 0x0178};

}  // namespace

uint32_t cp1252_to_unicode(uint8_t b) { return b >= 0x80 && b <= 0x9F ? kCp1252[b - 0x80] : b; }

size_t utf8_encode(uint32_t cp, char out[4]) {
  if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = REPLACEMENT;
  if (cp < 0x80) {
    out[0] = (char)cp;
    return 1;
  }
  if (cp < 0x800) {
    out[0] = (char)(0xC0 | (cp >> 6));
    out[1] = (char)(0x80 | (cp & 0x3F));
    return 2;
  }
  if (cp < 0x10000) {
    out[0] = (char)(0xE0 | (cp >> 12));
    out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[2] = (char)(0x80 | (cp & 0x3F));
    return 3;
  }
  out[0] = (char)(0xF0 | (cp >> 18));
  out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
  out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
  out[3] = (char)(0x80 | (cp & 0x3F));
  return 4;
}

uint32_t entity_codepoint(const char* name, size_t n) {
  if (n == 0) return 0;
  if (name[0] == '#') {
    if (n < 2) return 0;
    uint32_t v = 0;
    size_t i = 1;
    int base = 10;
    if (name[1] == 'x' || name[1] == 'X') {
      base = 16;
      i = 2;
      if (n < 3) return 0;
    }
    for (; i < n; i++) {
      const char c = name[i];
      int d;
      if (c >= '0' && c <= '9') d = c - '0';
      else if (base == 16 && c >= 'a' && c <= 'f') d = c - 'a' + 10;
      else if (base == 16 && c >= 'A' && c <= 'F') d = c - 'A' + 10;
      else return 0;
      v = v * (uint32_t)base + (uint32_t)d;
      if (v > 0x10FFFF) return REPLACEMENT;
    }
    if (v == 0 || (v >= 0xD800 && v <= 0xDFFF)) return REPLACEMENT;
    if (v >= 0x80 && v <= 0x9F) return cp1252_to_unicode((uint8_t)v);
    return v;
  }
  for (const Ent& e : kEnts)
    if (strlen(e.name) == n && memcmp(e.name, name, n) == 0) return e.cp;
  return 0;
}

void decode_entities(std::string& s) {
  if (s.find('&') == std::string::npos) return;
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size(); i++) {
    if (s[i] == '&') {
      size_t j = i + 1;
      while (j < s.size() && j - i <= 12 && s[j] != ';' && s[j] != '&' && s[j] != ' ') j++;
      if (j < s.size() && s[j] == ';') {
        const uint32_t cp = entity_codepoint(s.c_str() + i + 1, j - i - 1);
        if (cp) {
          char b[4];
          out.append(b, utf8_encode(cp, b));
          i = j;
          continue;
        }
      }
    }
    out += s[i];
  }
  s.swap(out);
}

}  // namespace text
