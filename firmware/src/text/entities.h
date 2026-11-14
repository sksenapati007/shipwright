// HTML character references and byte-to-codepoint helpers for the browser (plan 5, Phase 5, task 5D).
// Portable: no HAL, no Arduino.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string>

namespace text {

constexpr uint32_t REPLACEMENT = 0xFFFD;

// Codepoint for the text between '&' and ';' ("amp", "#65", "#x41"; no delimiters). 0 when unknown.
// Numeric references in 0x80..0x9F follow Windows-1252 (as browsers do); 0, surrogates and > 0x10FFFF give U+FFFD.
uint32_t entity_codepoint(const char* name, size_t n);

// Windows-1252 byte -> Unicode (0x80..0x9F mapped, the rest identical to Latin-1; undefined bytes map to themselves).
uint32_t cp1252_to_unicode(uint8_t b);

// Writes the UTF-8 form of cp (1..4 bytes, no NUL); invalid codepoints encode U+FFFD. Returns the length.
size_t utf8_encode(uint32_t cp, char out[4]);

// Replaces every "&name;" / "&#n;" / "&#xh;" in s with its UTF-8 text; unknown references are left as they are
// (used for attribute values such as href="a?x=1&amp;y=2").
void decode_entities(std::string& s);

}  // namespace text
