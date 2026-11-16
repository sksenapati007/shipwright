// Shloka of the day (Phase 9.9 S1, user-approved extra).
//
//  - 126 short Sanskrit verses (Bhagavad Gita, Upanishads, Vedas, Hitopadesha, Subhashitas, traditional prayers), all public domain
//    texts, each with its source reference and an English meaning written new for Shipwright. The table is generated into
//    sys/shloka_data.cpp by scripts/gen_shlokas.py (const data: flash, not DRAM).
//  - The verse of a LOCAL date is a pure function of the date: entry (days since 1970-01-01) % count, so it is stable for the whole day,
//    changes at local midnight, and every verse comes once per cycle (the generator shuffled the order). The pixel-art scene (gfx/shloka_art)
//    follows the same day number. No network, no cache file, no state.
// Portable: no HAL.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace sys::shloka {

struct Entry {
  const char* verse;    // UTF-8 Devanagari, one or two lines separated by '\n'
  const char* source;   // "Bhagavad Gita 2.47"
  const char* meaning;  // plain ASCII, 1-2 sentences
};

namespace data {
extern const Entry kEntries[];
extern const int kEntryCount;
}  // namespace data

constexpr int kMaxLineCp = 72;  // code points of one verse line (gen_shlokas.py enforces the same numbers)
constexpr int kMaxSource = 48;
constexpr int kMaxMeaning = 190;

int count();
const Entry* at(int index);  // nullptr when out of range
// Days since 1970-01-01 of a valid calendar date (month 1..12, day 1..days in month), -1 otherwise.
int day_number(int year, int month, int day);
// Index of the verse of a local date; -1 for an invalid date.
int index_for(int year, int month, int day);
// The verse of a local date; nullptr for an invalid date.
const Entry* today(int year, int month, int day);
// Scene (0..scenes-1) of a local date: the day number, moved on by one scene every full cycle through the verses so a verse does not
// always sit with the same picture. -1 for an invalid date or scenes <= 0.
int scene_for(int year, int month, int day, int scenes);

}  // namespace sys::shloka
