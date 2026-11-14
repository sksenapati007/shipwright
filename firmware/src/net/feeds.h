// RSS / Atom news feeds (Phase 8 task 8R, user-approved extra). Portable: hal::net, hal::fs, hal::clock, hal::power and
// portable modules only.
//
//  - /data/feeds.json  {"v":1,"feeds":[{"name":"BBC","url":"https://..."}]}: at most 10 feeds. Created with the preset list
//    (default_feeds: Indian, world and tech publishers) only when the file does not exist; an empty list the user saved
//    stays empty. Written by
//    the News app (Manage feeds, on-screen keyboard) or pushed from Harbor as a plain file; the device validates it on
//    every load (http(s) URLs only, duplicates and bad entries dropped, the rest kept). A bare string in "feeds" is
//    taken as a URL.
//  - /data/news.json   {"v":1,"fetched":N,"items":[{"title":..,"source":..,"time":..,"link":..}]}: the newest
//    kMaxHeadlines items over all feeds, so News works with Wi-Fi off.
//  - The parser is a small streaming tolerant tokenizer (no expat): RSS 2.0, RSS 1.0 (rdf), Atom; CDATA, entities,
//    numeric character references, XML comments, ISO-8859-1 declared feeds. Memory stays flat whatever the feed
//    size: only one item is held at a time. A feed is read up to kMaxFeedBytes (512 KB); a longer one is cut there and
//    the items seen so far are kept. HTTP, TLS and parsing hold a sys::perf::Boost.
//  - Everything large (the headline table, the news.json text) lives in PSRAM; callers pass the buffers.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string>

#include "budget.h"

namespace net {
namespace feeds {

constexpr int kMaxFeeds = 10;
constexpr int kMaxHeadlines = 50;               // newest N over all feeds, kept in /data/news.json
constexpr int kMaxItemsPerFeed = 50;            // items read from one feed (feeds list newest first)
constexpr size_t kMaxFeedBytes = budget::FEEDS_FEED_READ_MAX;    // bytes read from one feed
constexpr size_t kMaxFeedsDoc = 8 * 1024;       // feeds.json
constexpr size_t kMaxNewsDoc = budget::FEEDS_NEWS_DOC_MAX;       // news.json (50 items of at most about 600 bytes each is 30 KB)
constexpr size_t kTitleCap = 160;               // NUL included
constexpr size_t kSourceCap = 40;
constexpr size_t kLinkCap = 384;
constexpr size_t kNameCap = 40;
constexpr size_t kUrlCap = 200;
constexpr const char* kFeedsPath = "/data/feeds.json";
constexpr const char* kNewsPath = "/data/news.json";

struct Feed {
  char name[kNameCap] = {0};  // "" = use the feed's own title
  char url[kUrlCap] = {0};
};

struct Headline {
  char title[kTitleCap] = {0};
  char source[kSourceCap] = {0};
  char link[kLinkCap] = {0};  // "" when the item has no usable http(s) link
  int64_t time = 0;           // unix seconds, 0 = unknown
};

enum class Err : uint8_t { Ok, NoFeeds, Offline, Http, BadFeed, TooLarge, Io, NoMemory };
const char* message(Err e);  // user-facing line

// ---- the feed list ----
// Parses feeds.json text into out (up to `max`); returns the number kept, -1 when the text is not a feeds document.
int parse_feeds_json(const char* json, size_t n, Feed* out, int max);
std::string feeds_json(const Feed* f, int n);
// Validates a URL typed by the user: trims, adds https:// to a bare host, requires http(s) and a host, at most
// kUrlCap - 1 bytes. False (out untouched) when unusable.
bool normalise_url(const char* typed, char* out, size_t cap);
// Display name for a URL: its host without a leading "www." (kNameCap).
void host_name(const char* url, char* out, size_t cap);
// Adds a feed (name "" = host name); false when full, a duplicate URL, or not http(s). Returns the new count via n.
bool add_feed(Feed* list, int* n, const char* name, const char* url);
void remove_feed(Feed* list, int* n, int index);
// The preset list shipped on a fresh card (3 Indian, 3 world, 3 tech; official publisher RSS/Atom URLs). Returns the count.
int default_feeds(Feed* out, int max);
// card file; 0 when invalid. A missing file (card mounted) is created from default_feeds and those are returned.
int load_feeds(Feed* out, int max);
bool save_feeds(const Feed* f, int n);

// ---- headlines on the card ----
bool parse_news_json(const char* json, size_t n, Headline* out, int cap, int* count, int64_t* fetched);
// Writes into buf (cap bytes, NUL-terminated); returns the length, 0 when it does not fit.
size_t news_json(const Headline* h, int n, int64_t fetched, char* buf, size_t cap);
bool load_news(Headline* out, int cap, int* count, int64_t* fetched);  // false: missing / corrupt
bool save_news(const Headline* h, int n, int64_t fetched);

// ---- dates ----
// RFC 822 / 2822 ("Tue, 10 Jun 2025 04:00:00 +0200", "10 Jun 25 04:00 GMT", zones Z/UT/GMT/EST/EDT/CST/CDT/MST/MDT/PST/PDT
// and +-hhmm) and ISO 8601 / RFC 3339 ("2025-06-10T04:00:00Z", "...+02:00", fractions, a bare date). UTC unix seconds,
// 0 when the text is not a date.
int64_t parse_date(const char* s);

// ---- streaming parser ----
using EmitFn = void (*)(void* ctx, const Headline& h);

class Parser {
 public:
  Parser(EmitFn fn, void* ctx, int64_t now);
  // false: stop reading (kMaxItemsPerFeed items delivered, or the document is nested too deep).
  bool feed(const uint8_t* p, size_t n);
  void finish();                       // end of input
  bool recognised() const { return root_; }  // an <rss>, <feed> or <rdf:RDF> root was seen
  int items() const { return items_; }
  const char* title() const { return feed_title_; }
  bool stopped() const { return stopped_; }

 private:
  static constexpr int kDepth = 24;
  static constexpr size_t kTagCap = 1536;
  static constexpr size_t kTextCap = 2048;
  enum class St : uint8_t { Text, Tag, Comment, CData };
  enum class Fld : uint8_t { None, Title, Link, Guid, Pub, Upd, FeedTitle };

  void byte(uint8_t c);
  void text_byte(uint8_t c);
  void cdata_byte(uint8_t c);
  void tag_done();
  void open(const std::string& name, const std::string& attrs, bool self_close);
  void close(const std::string& name);
  void end_field();
  void end_item();

  EmitFn fn_;
  void* ctx_;
  int64_t now_;
  St st_ = St::Text;
  std::string tag_, text_;
  char quote_ = 0;
  bool after_eq_ = false, tag_over_ = false, text_over_ = false;
  int dashes_ = 0, brk_ = 0;
  bool latin1_ = false, root_ = false, stopped_ = false;
  char names_[kDepth][16];
  int depth_ = 0;
  // current item / field
  bool in_item_ = false;
  int item_depth_ = 0;
  Fld fld_ = Fld::None;
  int fld_depth_ = 0;
  bool link_from_href_ = false, link_alt_ = false;
  char title_[kTitleCap], link_[kLinkCap], guid_[kLinkCap];
  int64_t pub_ = 0, upd_ = 0;
  char feed_title_[kSourceCap] = {0};
  int items_ = 0;
};

// ---- merging ----
// Keeps the newest `cap` headlines (stable: an equal time goes after what is already there), dropping repeats (same
// link, or same title and source when there is no link).
class Collector {
 public:
  Collector(Headline* buf, int cap) : h_(buf), cap_(cap) {}
  void add(const Headline& h);
  int count() const { return n_; }

 private:
  Headline* h_;
  int cap_;
  int n_ = 0;
};

// ---- network (the caller holds the radio and has joined) ----
// GET one feed and add its items (source = the feed's name, or its own title, or its host) to `out`.
// `http_status` (optional) gets the HTTP status or the negative HAL code. Ok also when the feed was cut at the size cap.
Err fetch_feed(const Feed& f, Collector& out, int* http_status = nullptr);

struct Report {
  int ok = 0, failed = 0;
  Err first_error = Err::Ok;
  char failed_name[kNameCap] = {0};  // first feed that failed
};
// Fetches every feed into the newest-N table `out` (cap entries, PSRAM) and writes /data/news.json when at least one feed
// answered. Returns Ok, or the error of the first failure when none did (the saved file is left alone then).
Err refresh(const Feed* feeds, int n, Headline* out, int cap, int* out_n, int64_t* fetched, Report* rep = nullptr);

}  // namespace feeds
}  // namespace net
