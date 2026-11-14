// Gmail and Drive snapshots (Phase 8 task 8G, user-approved extra). Portable: hal::fs, hal::power only.
//
// Harbor signs in to Google in the browser (the user's own client ID, the token lives only in Harbor's memory), fetches the
// newest Gmail headers and a recent Drive file list, and PUTs them as plain files over the existing /data channel. The
// device never holds a Google token and never contacts Google: it only reads these two files.
//
//  - /data/gmail.json  {"v":1,"fetched":N,"items":[{"from":..,"subject":..,"snippet":..,"date":unixSeconds}]}
//    newest first, at most kMaxMail kept.
//  - /data/drive.json  {"v":1,"fetched":N,"items":[{"name":..,"type":..,"modified":unixSeconds,"size":bytes}]}
//    most recently modified first, at most kMaxFiles kept. type is a short label ("Doc", "Sheet", "PDF", ...);
//    size 0 means unknown (Google-native files have none).
// Both files are validated on every load: text fields are cut to their caps on a UTF-8 boundary, control characters
// become spaces, entries without a subject / name are dropped, unknown keys are ignored.
// Big buffers (the document text) are PSRAM; callers hold the entry tables (PSRAM too).
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "budget.h"

namespace net {
namespace gsnap {

constexpr int kMaxMail = 30;
constexpr int kMaxFiles = 50;
constexpr size_t kMaxDoc = budget::GSNAP_DOC_MAX;
constexpr const char* kMailPath = "/data/gmail.json";
constexpr const char* kDrivePath = "/data/drive.json";

struct Mail {
  char from[48] = {0};
  char subject[112] = {0};
  char snippet[160] = {0};
  int64_t date = 0;  // unix seconds, 0 = unknown
};
struct File {
  char name[96] = {0};
  char type[24] = {0};
  int64_t modified = 0;
  int64_t size = 0;  // bytes, 0 = unknown
};

// Parse JSON text into out (up to cap). False when the text is not a snapshot document.
bool parse_mail(const char* json, size_t n, Mail* out, int cap, int* count, int64_t* fetched);
bool parse_drive(const char* json, size_t n, File* out, int cap, int* count, int64_t* fetched);
// Card files. False: missing or corrupt.
bool load_mail(Mail* out, int cap, int* count, int64_t* fetched);
bool load_drive(File* out, int cap, int* count, int64_t* fetched);

}  // namespace gsnap
}  // namespace net
