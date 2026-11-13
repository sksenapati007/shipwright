// /data/settings.json (plan 2.9): flat key/value store, typed defaults, unknown keys (and nested values such as
// the timezone object) preserved verbatim across load/save. Works without a card (defaults, in memory).
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string>

namespace sys::settings {

constexpr const char* PATH = "/data/settings.json";

// Reads the file (falls back to .tmp). No card or no file leaves defaults; returns true if a file was parsed.
// A corrupt file is ignored (defaults) and returns false.
bool load();
// Writes atomically. False with no card.
bool save();
// Forget all in-memory values (back to defaults); does not touch the file.
void reset();

int32_t get_int(const char* key, int32_t def_override = INT32_MIN);   // INT32_MIN: use the built-in default
bool get_bool(const char* key);
// Copies the string value (or built-in default, or "") into out. Returns true if a stored value was used.
bool get_str(const char* key, char* out, size_t cap);

// Setters mutate memory only; call save() to persist.
void set_int(const char* key, int32_t v);
void set_bool(const char* key, bool v);
void set_str(const char* key, const char* v);
// Raw JSON value (object/array/number/string literal already encoded). Returns false if not valid-looking JSON.
bool set_raw(const char* key, const char* json);
bool get_raw(const char* key, std::string& out);  // stored raw JSON, else false
bool has(const char* key);

}  // namespace sys::settings
