// JSON filter for ship.fetch (plan 3.1, Phase 5 task 5E). Works on a complete in-memory document, outside the Lua heap.
//  - pick(): keeps only the listed dotted fields. A path walks object keys; arrays are transparent (the rest of the
//    path applies to every element). A path ending on an object or array keeps that whole value. Output is compact-ish
//    JSON (values are copied verbatim, so whitespace inside a kept value survives).
//  - rows(): navigates a dotted path of object keys to an array and hands each element, optionally picked, to a callback
//    as JSON text. The callback returns false to stop. The rest of the document after the array is not validated.
// The whole document is syntax-checked up to the point it is consumed: strings, numbers, literals, nesting <= MAX_DEPTH.
// Scratch buffers come from hal::power::psram_alloc and are freed before return (pick output: free_out()).
// Portable: no Lua headers.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "budget.h"

namespace net::jsonfilter {

constexpr int MAX_PICKS = 16;
constexpr int MAX_DEPTH = 20;                 // ponytail: recursion on the main task stack, upgrade path: explicit stack
constexpr size_t PICK_OUT_MAX = budget::FETCH_JSON_PSRAM;  // filtered document
constexpr size_t ROW_MAX = budget::JSON_ROW_MAX;       // one (picked) row

enum class Result : uint8_t { Ok, BadJson, TooLarge, NoMemory };

struct Picks {
  const char* path[MAX_PICKS];  // NUL-terminated dotted paths; must outlive the call
  int n = 0;
};
bool path_ok(const char* p);  // non-empty dotted path, no empty segment, at most 64 characters

// Filters the whole document. On Ok *out holds a NUL-terminated buffer (*out_n bytes, free with free_out).
Result pick(const char* in, size_t n, const Picks& picks, char** out, size_t* out_n);
void free_out(char* out);

using RowFn = bool (*)(void* ctx, const char* json, size_t n);
// rows_path "" or "." means the document root is the array. picks may be null (rows passed through verbatim).
// *count is the number of rows delivered (the one that returned false included).
Result rows(const char* in, size_t n, const char* rows_path, const Picks* picks, RowFn fn, void* ctx, size_t* count);

}  // namespace net::jsonfilter
