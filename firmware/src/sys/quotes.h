// Thought of the day (Phase 9.8 Q1, user-approved extra).
//
//  - BUILT-IN: 366 short quotes by authors who died before 1956 (public domain era), generated into sys/quotes_data.cpp by
//    scripts/gen_quotes.py (const data: flash, not DRAM). Text is at most kBuiltinMaxText plain printable ASCII characters.
//    Today's built-in quote is a pure function of the LOCAL date: the day of the year picks the entry (day 366 has its own),
//    so it is stable for the whole day and changes at local midnight.
//  - ONLINE: https://zenquotes.io/api/random (no key; answer [{"q":..,"a":..,"h":..}]). It is fetched at most ONCE per local
//    day, and only by a caller that already has Wi-Fi up (fetch_if_due() never turns the radio on): the hourly weather wake of
//    Smart and Time & weather, or the sleep-time draw after a Wi-Fi session. Even a failed try counts: no second request that
//    day. The answer is validated (non-empty, text <= kOnlineMaxText, author <= kMaxAuthor, HTML stripped, plain printable;
//    ZenQuotes' rate-limit notice, whose "author" is "zenquotes.io", is rejected) and saved with its local date in
//    /data/quote.json; that quote is used for the rest of that day. With no fresh online quote the built-in one is used.
//  - ZenQuotes asks for attribution: wherever an ONLINE quote is shown the page carries kCredit (never for built-in quotes).
// Characters: the sanitizer keeps U+0020..U+007E and U+00A1..U+00FF in quotes (the serif fonts cover that range) and U+0100..U+017F
// in authors (the small fonts do); typographic quotes and dashes become ASCII; any other character rejects the answer.
// Portable: hal/*, sys/*.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace sys::quotes {

// The generated list (sys/quotes_data.cpp).
namespace data {
struct Entry {
  const char* text;
  uint8_t author;  // index into kAuthors
};
extern const char* const kAuthors[];
extern const int kAuthorCount;
extern const Entry kEntries[];
extern const int kEntryCount;
}  // namespace data

constexpr int kBuiltinMaxText = 160;
constexpr int kOnlineMaxText = 240;  // bytes of the cleaned UTF-8 text
constexpr int kMaxAuthor = 60;       // bytes
constexpr const char* kPath = "/data/quote.json";
constexpr const char* kUrl = "https://zenquotes.io/api/random";
constexpr const char* kCredit = "Quotes by ZenQuotes";

struct Quote {
  char text[kOnlineMaxText + 1] = "";
  char author[kMaxAuthor + 1] = "";
  bool online = false;
  int id = 0;  // built-in: index in the list (0..count-1); online: 1000 + hash(text) % 9000. Part of the lock baseline record.
};

// ---- built-in list ----
int builtin_count();
bool builtin_at(int index, Quote* out);  // false when out of range
// 1..366 for a valid date (month 1..12, day 1..days in month); 0 otherwise.
int day_of_year(int year, int month, int day);
// List index for a local date: (day of year - 1) % count; -1 for an invalid date.
int builtin_index(int year, int month, int day);

// ---- the day's quote ----
// yyyymmdd as one number (0 for an invalid date).
int date_key(int year, int month, int day);
// The quote of a local date: the saved online quote when /data/quote.json holds one for exactly this date, else the built-in one.
// False only for an invalid date.
bool today(int year, int month, int day, Quote* out);
bool load_online(int date_key, Quote* out);  // false: no file, bad file, or saved for another date
bool save_online(int date_key, const Quote& q);
int online_id(const char* text);

// ---- fetching ----
// Cleans one JSON string value or HTML fragment into `out` (cap bytes): decoded, tags dropped, entities decoded, typographic
// characters mapped to ASCII, whitespace collapsed and trimmed. False when a character is not allowed (see above) or the result
// is empty or longer than cap - 1. max_cp is the highest code point kept (0xFF for quotes, 0x17F for authors).
bool clean_text(const char* in, size_t n, uint32_t max_cp, char* out, size_t cap);
// Parses a ZenQuotes answer ([{"q":..,"a":..}] or one {"q":..,"a":..} object) and validates it; fills text, author, online, id.
bool parse_zenquotes(const char* json, size_t n, Quote* out);
// No attempt was made for this local date yet (NVS sw.lk_qd).
bool fetch_due(int date_key);
enum class Fetch : uint8_t { NotDue, NoWifi, Failed, Ok };
// If an attempt is due for `date_key` AND Wi-Fi is already joined (hal::net::joined()): records the attempt, requests kUrl with
// strict timeouts (User-Agent Shipwright/1), validates and saves the answer. NoWifi leaves the attempt unrecorded.
Fetch fetch_if_due(int date_key);

}  // namespace sys::quotes
