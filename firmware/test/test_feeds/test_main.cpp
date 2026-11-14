// test_feeds (Phase 8 task 8R): RSS 2.0 / RSS 1.0 / Atom streaming parser (CDATA, entities, comments, Latin-1, odd chunk
// boundaries, caps), dates, the newest-N merge, /data/feeds.json (validated), /data/news.json, fetching through the host
// net HAL (fixtures), and the News and Manage feeds screens (goldens: news_list.png, news_scrolled.png,
// news_nofeeds.png, news_nonews.png, news_feeds.png, news_feeds_entry.png, news_feeds_menu.png, news_busy.png).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <vector>

#include "apps/browser.h"
#include "apps/news.h"
#include "apps/shell.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/fs.h"
#include "hal/host/hooks.h"
#include "hal/power.h"
#include "net/feeds.h"
#include "sys/perf.h"
#include "sys/radio.h"
#include "sys/settings.h"
#include "ui/widgets.h"

namespace sh = apps::shell;
namespace nw = apps::news;
namespace F = net::feeds;
using input::Key;
typedef std::vector<uint8_t> Bytes;

static const int64_t T0 = 1794560400;  // 2026-11-13 09:00 UTC
static std::string g_tmp;

// ---------------------------------------------------------------- helpers
static void mkdirs_for(const std::string& full) {
  for (size_t i = 1; i < full.size(); i++)
    if (full[i] == '/') mkdir(full.substr(0, i).c_str(), 0755);
}
static void put(const std::string& rel, const std::string& data) {
  std::string full = g_tmp + rel;
  mkdirs_for(full);
  FILE* f = fopen(full.c_str(), "wb");
  TEST_ASSERT_NOT_NULL(f);
  fwrite(data.data(), 1, data.size(), f);
  fclose(f);
}
static bool get(const std::string& rel, std::string& out) {
  FILE* f = fopen((g_tmp + rel).c_str(), "rb");
  if (!f) return false;
  char b[4096];
  size_t n;
  out.clear();
  while ((n = fread(b, 1, sizeof b, f)) > 0) out.append(b, n);
  fclose(f);
  return true;
}
static bool exists(const std::string& rel) {
  struct stat st;
  return stat((g_tmp + rel).c_str(), &st) == 0;
}

struct Fx {
  std::string url, body;
  int status;
};
static std::vector<Fx> g_fx;
static void fx_add(const std::string& url, const std::string& body, int status = 200) {
  for (auto& f : g_fx)
    if (f.url == url) {
      f.body = body;
      f.status = status;
      return;
    }
  g_fx.push_back({url, body, status});
}
static void fx_flush() {
  std::string js = "{";
  for (size_t i = 0; i < g_fx.size(); i++) {
    char name[32];
    snprintf(name, sizeof name, "/fx/f%zu.bin", i);
    put(name, g_fx[i].body);
    char buf[64];
    snprintf(buf, sizeof buf, "\"status\":%d,\"file\":\"f%zu.bin\"", g_fx[i].status, i);
    js += (i ? "," : "") + std::string("\"") + g_fx[i].url + "\":{" + buf + "}";
  }
  js += "}";
  put("/fx/fixtures.json", js);
  TEST_ASSERT_TRUE(hal::host::net_load_fixtures((g_tmp + "/fx/fixtures.json").c_str()));
}
static void join_wifi() {
  TEST_ASSERT_TRUE(hal::net::wifi_on());
  TEST_ASSERT_TRUE(hal::net::join("home", "pw", 1000));
}

// ---- sample feeds ----
static const char* kRss =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    "<rss version=\"2.0\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\" xmlns:atom=\"http://www.w3.org/2005/Atom\">\n"
    "<channel>\n<title>Example &amp; Co News</title>\n<link>https://example.com/</link>\n"
    "<atom:link href=\"https://example.com/feed.xml\" rel=\"self\" type=\"application/rss+xml\"/>\n"
    "<image><title>Logo title</title><url>https://example.com/logo.png</url></image>\n"
    "<item>\n <title><![CDATA[Fish & chips <b>win</b> award]]></title>\n"
    " <link>https://example.com/a?x=1&amp;y=2</link>\n <guid isPermaLink=\"false\">abc-1</guid>\n"
    " <pubDate>Fri, 13 Nov 2026 08:30:00 GMT</pubDate>\n <description>ignored &lt;p&gt;</description>\n</item>\n"
    "<!-- a comment <item><title>no</title></item> -->\n"
    "<item>\n <title>Caf&#233; opens &#x1F600; &quot;today&quot;</title>\n <link>https://example.com/b</link>\n"
    " <pubDate>Fri, 13 Nov 2026 06:00:00 +0200</pubDate>\n</item>\n"
    "<item><title>No link, guid permalink</title><guid>https://example.com/c</guid><dc:date>2026-11-12T09:00:00Z</dc:date></item>\n"
    "<item><title>Bad link</title><link>javascript:alert(1)</link></item>\n"
    "<item><link>https://example.com/d</link></item>\n"
    "</channel></rss>\n";

static const char* kAtom =
    "<?xml version=\"1.0\"?>\n<feed xmlns=\"http://www.w3.org/2005/Atom\">\n<title type=\"text\">Atom Blog</title>\n"
    "<link rel=\"self\" href=\"https://blog.example/atom.xml\"/>\n<updated>2026-11-13T08:00:00Z</updated>\n"
    "<entry>\n <title type=\"html\">Release &lt;i&gt;2.0&lt;/i&gt; is out</title>\n"
    " <link rel=\"replies\" href=\"https://blog.example/r\"/>\n"
    " <link rel=\"alternate\" type=\"text/html\" href=\"https://blog.example/post/2?a=1&amp;b=2\"/>\n"
    " <published>2026-11-13T07:00:00+01:00</published>\n <updated>2026-11-13T07:30:00Z</updated>\n</entry>\n"
    "<entry>\n <title>Second</title>\n <link href=\"https://blog.example/post/1\"/>\n"
    " <updated>2026-11-12T10:00:00.123Z</updated>\n</entry>\n</feed>\n";

static const char* kRdf =
    "<?xml version=\"1.0\"?>\n<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\" "
    "xmlns=\"http://purl.org/rss/1.0/\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\">\n"
    "<channel rdf:about=\"x\"><title>RDF Feed</title><link>https://r.example/</link></channel>\n"
    "<item rdf:about=\"https://r.example/1\"><title>One</title><link>https://r.example/1</link>"
    "<dc:date>2026-11-13T00:00:00+00:00</dc:date></item>\n</rdf:RDF>\n";

struct Got {
  std::vector<F::Headline> v;
  std::string feed_title;
};
static void collect_cb(void* ctx, const F::Headline& h) { ((Got*)ctx)->v.push_back(h); }

static Got parse_chunks(const std::string& doc, size_t chunk, int64_t now = T0) {
  Got g;
  F::Parser p(collect_cb, &g, now);
  for (size_t i = 0; i < doc.size() && !p.stopped(); i += chunk) {
    const size_t n = doc.size() - i < chunk ? doc.size() - i : chunk;
    p.feed((const uint8_t*)doc.data() + i, n);
  }
  p.finish();
  g.feed_title = p.title();
  return g;
}

void setUp() {
  hal::host::reset_all();
  sys::radio::reset();
  sys::settings::reset();
  sys::perf::reset();
  nw::reset();
  sh::reset();
  g_fx.clear();
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/feeds_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_tmp = d;
  hal::host::fs_set_root(g_tmp.c_str());
  TEST_ASSERT_TRUE(hal::fs::mount());
  hal::host::clock_set_rtc_ok(true);
  hal::clock::set(T0);
}
void tearDown() {
  nw::reset();
  std::string cmd = "rm -rf '" + g_tmp + "'";
  (void)!system(cmd.c_str());
  hal::host::fs_set_root(nullptr);
}

// ---- goldens ----
static bool read_file(const std::string& p, Bytes& out) {
  FILE* f = fopen(p.c_str(), "rb");
  if (!f) return false;
  uint8_t buf[4096];
  size_t n;
  out.clear();
  while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.insert(out.end(), buf, buf + n);
  fclose(f);
  return true;
}
static void write_file(const std::string& p, const Bytes& b) {
  FILE* f = fopen(p.c_str(), "wb");
  if (!f) return;
  fwrite(b.data(), 1, b.size(), f);
  fclose(f);
}
static void check_golden(const char* name) {
  static uint8_t logical[gfx::LOGICAL_STRIDE * gfx::H];
  gfx::to_logical(hal::display::fb(), logical);
  Bytes now(gfx::png_size_bound(gfx::W, gfx::H, gfx::LOGICAL_STRIDE));
  const size_t n = gfx::png_encode(logical, gfx::W, gfx::H, gfx::LOGICAL_STRIDE, now.data(), now.size());
  TEST_ASSERT_TRUE(n > 0);
  now.resize(n);
  const std::string path = std::string("test/golden/") + name + ".png";
  if (getenv("UPDATE_GOLDEN")) {
    mkdir("test/golden", 0755);
    write_file(path, now);
    return;
  }
  Bytes want;
  if (!read_file(path, want)) {
    write_file(std::string("test/golden/") + name + ".actual.png", now);
    TEST_FAIL_MESSAGE("golden missing (run with UPDATE_GOLDEN=1)");
  }
  if (want != now) {
    write_file(std::string("test/golden/") + name + ".actual.png", now);
    TEST_FAIL_MESSAGE("golden mismatch; see <name>.actual.png");
  }
}

// ---------------------------------------------------------------- parser
void test_rss_items() {
  const Got g = parse_chunks(kRss, 100000);
  TEST_ASSERT_EQUAL_STRING("Example & Co News", g.feed_title.c_str());
  TEST_ASSERT_EQUAL(4, (int)g.v.size());  // the title-less item and the commented one are not there
  TEST_ASSERT_EQUAL_STRING("Fish & chips win award", g.v[0].title);
  TEST_ASSERT_EQUAL_STRING("https://example.com/a?x=1&y=2", g.v[0].link);
  TEST_ASSERT_EQUAL_INT64(1794558600, g.v[0].time);
  TEST_ASSERT_EQUAL_STRING("Example & Co News", g.v[0].source);
  TEST_ASSERT_EQUAL_STRING("Caf\xC3\xA9 opens \xF0\x9F\x98\x80 \"today\"", g.v[1].title);
  TEST_ASSERT_EQUAL_INT64(1794542400, g.v[1].time);  // +0200
  TEST_ASSERT_EQUAL_STRING("No link, guid permalink", g.v[2].title);
  TEST_ASSERT_EQUAL_STRING("https://example.com/c", g.v[2].link);  // the guid stands in
  TEST_ASSERT_EQUAL_INT64(1794474000, g.v[2].time);                // dc:date
  TEST_ASSERT_EQUAL_STRING("Bad link", g.v[3].title);
  TEST_ASSERT_EQUAL_STRING("", g.v[3].link);  // javascript: is not a link
  TEST_ASSERT_EQUAL_INT64(0, g.v[3].time);
}

void test_atom_entries() {
  const Got g = parse_chunks(kAtom, 100000);
  TEST_ASSERT_EQUAL_STRING("Atom Blog", g.feed_title.c_str());
  TEST_ASSERT_EQUAL(2, (int)g.v.size());
  TEST_ASSERT_EQUAL_STRING("Release 2.0 is out", g.v[0].title);
  TEST_ASSERT_EQUAL_STRING("https://blog.example/post/2?a=1&b=2", g.v[0].link);  // rel=alternate, not replies
  TEST_ASSERT_EQUAL_INT64(1794549600, g.v[0].time);                                 // published wins over updated
  TEST_ASSERT_EQUAL_STRING("Second", g.v[1].title);
  TEST_ASSERT_EQUAL_STRING("https://blog.example/post/1", g.v[1].link);
  TEST_ASSERT_EQUAL_INT64(1794477600, g.v[1].time);  // fraction ignored
}

void test_rss1_rdf() {
  const Got g = parse_chunks(kRdf, 100000);
  TEST_ASSERT_EQUAL(1, (int)g.v.size());
  TEST_ASSERT_EQUAL_STRING("RDF Feed", g.feed_title.c_str());
  TEST_ASSERT_EQUAL_STRING("One", g.v[0].title);
  TEST_ASSERT_EQUAL_STRING("https://r.example/1", g.v[0].link);
  TEST_ASSERT_EQUAL_INT64(1794528000, g.v[0].time);
}

void test_chunk_boundaries_do_not_matter() {
  const char* docs[] = {kRss, kAtom, kRdf};
  for (const char* d : docs) {
    const Got whole = parse_chunks(d, 100000);
    const size_t sizes[] = {1, 2, 3, 7, 64};
    for (size_t sz : sizes) {
      const Got g = parse_chunks(d, sz);
      TEST_ASSERT_EQUAL(whole.v.size(), g.v.size());
      TEST_ASSERT_EQUAL_STRING(whole.feed_title.c_str(), g.feed_title.c_str());
      for (size_t i = 0; i < g.v.size(); i++) {
        TEST_ASSERT_EQUAL_STRING(whole.v[i].title, g.v[i].title);
        TEST_ASSERT_EQUAL_STRING(whole.v[i].link, g.v[i].link);
        TEST_ASSERT_EQUAL_INT64(whole.v[i].time, g.v[i].time);
      }
    }
  }
}

void test_tolerance() {
  // Latin-1 declared, unclosed <br>, upper-case tags, a '>' inside an attribute value, CDATA holding ']' and ']]'.
  const std::string doc =
      "<?xml version=\"1.0\" encoding=\"ISO-8859-1\"?><RSS><CHANNEL><TITLE>T</TITLE>"
      "<ITEM data-x=\"a>b\"><TITLE>Caf\xE9 <![CDATA[a]b]]c]]></TITLE><LINK>http://old.example/x</LINK>"
      "<PUBDATE>Tue, 10 Jun 2025 04:00:00 GMT</PUBDATE></ITEM>"
      "<ITEM><TITLE>Second<br>line</TITLE></ITEM></CHANNEL></RSS>";
  const Got g = parse_chunks(doc, 100000);
  TEST_ASSERT_EQUAL(2, (int)g.v.size());
  TEST_ASSERT_EQUAL_STRING("Caf\xC3\xA9 a]b]]c", g.v[0].title);
  TEST_ASSERT_EQUAL_STRING("http://old.example/x", g.v[0].link);
  TEST_ASSERT_EQUAL_STRING("Secondline", g.v[1].title);  // <br> dropped (no space inserted by a bare tag in a word)
}

void test_not_a_feed_and_future_dates() {
  Got g;
  F::Parser p(collect_cb, &g, T0);
  const char* html = "<html><body><h1>Not a feed</h1><item><title>x</title></item></body></html>";
  p.feed((const uint8_t*)html, strlen(html));
  TEST_ASSERT_FALSE(p.recognised());
  // A date far in the future is shown as now.
  const std::string doc =
      "<rss><channel><item><title>Future</title><pubDate>Fri, 13 Nov 2030 08:30:00 GMT</pubDate></item></channel></rss>";
  const Got f = parse_chunks(doc, 1000);
  TEST_ASSERT_EQUAL(1, (int)f.v.size());
  TEST_ASSERT_EQUAL_INT64(T0, f.v[0].time);
}

void test_item_cap_stops_the_parser() {
  std::string doc = "<rss><channel><title>Big</title>";
  for (int i = 0; i < 80; i++) {
    char b[160];
    snprintf(b, sizeof b, "<item><title>Story %d</title><link>https://big.example/%d</link></item>", i, i);
    doc += b;
  }
  doc += "</channel></rss>";
  Got g;
  F::Parser p(collect_cb, &g, T0);
  const bool more = p.feed((const uint8_t*)doc.data(), doc.size());
  TEST_ASSERT_FALSE(more);
  TEST_ASSERT_TRUE(p.stopped());
  TEST_ASSERT_EQUAL(F::kMaxItemsPerFeed, (int)g.v.size());
  TEST_ASSERT_EQUAL_STRING("Story 0", g.v[0].title);
}

void test_depth_and_long_text_are_bounded() {
  std::string deep = "<rss>";
  for (int i = 0; i < 40; i++) deep += "<a>";
  Got g;
  F::Parser p(collect_cb, &g, T0);
  TEST_ASSERT_FALSE(p.feed((const uint8_t*)deep.data(), deep.size()));
  // A 20 KB title is cut to the field cap on a character boundary.
  std::string doc = "<rss><channel><item><title>";
  for (int i = 0; i < 10000; i++) doc += "\xC3\xA9";
  doc += "</title></item></channel></rss>";
  const Got g2 = parse_chunks(doc, 4096);
  TEST_ASSERT_EQUAL(1, (int)g2.v.size());
  const size_t n = strlen(g2.v[0].title);
  TEST_ASSERT_TRUE(n < F::kTitleCap);
  TEST_ASSERT_EQUAL(0, n % 2);  // no half character
}

// ---------------------------------------------------------------- dates
void test_dates() {
  TEST_ASSERT_EQUAL_INT64(1794558600, F::parse_date("Fri, 13 Nov 2026 08:30:00 GMT"));
  TEST_ASSERT_EQUAL_INT64(1794555000, F::parse_date("Fri, 13 Nov 2026 08:30 +0100"));
  TEST_ASSERT_EQUAL_INT64(1794578400, F::parse_date("13 Nov 26 09:00 EST"));
  TEST_ASSERT_EQUAL_INT64(T0, F::parse_date("2026-11-13T09:00:00Z"));
  TEST_ASSERT_EQUAL_INT64(T0, F::parse_date("2026-11-13T10:00:00+01:00"));
  TEST_ASSERT_EQUAL_INT64(T0, F::parse_date("2026-11-13T04:00:00-05:00"));
  TEST_ASSERT_EQUAL_INT64(T0, F::parse_date("2026-11-13 09:00:00"));
  TEST_ASSERT_EQUAL_INT64(T0, F::parse_date("  2026-11-13T09:00:00.987Z"));
  TEST_ASSERT_EQUAL_INT64(1794528000, F::parse_date("2026-11-13"));
  TEST_ASSERT_EQUAL_INT64(1961625600, F::parse_date("Sun, 29 Feb 2032 00:00:00 GMT"));
  TEST_ASSERT_EQUAL_INT64(0, F::parse_date(nullptr));
  TEST_ASSERT_EQUAL_INT64(0, F::parse_date(""));
  TEST_ASSERT_EQUAL_INT64(0, F::parse_date("yesterday"));
  TEST_ASSERT_EQUAL_INT64(0, F::parse_date("1970-01-01T00:00:00Z"));
  TEST_ASSERT_EQUAL_INT64(0, F::parse_date("2026-13-01T00:00:00Z"));
  TEST_ASSERT_EQUAL_INT64(0, F::parse_date("Fri, 32 Nov 2026 08:30:00 GMT"));
  TEST_ASSERT_EQUAL_INT64(0, F::parse_date("Fri, 13 Foo 2026 08:30:00 GMT"));
  TEST_ASSERT_EQUAL_INT64(0, F::parse_date("Fri, 13 Nov 2026 25:00:00 GMT"));
}

// ---------------------------------------------------------------- merge
static F::Headline hl(const char* title, const char* src, const char* link, int64_t t) {
  F::Headline h;
  snprintf(h.title, sizeof h.title, "%s", title);
  snprintf(h.source, sizeof h.source, "%s", src);
  snprintf(h.link, sizeof h.link, "%s", link);
  h.time = t;
  return h;
}

void test_collector_orders_caps_and_dedupes() {
  F::Headline buf[4];
  F::Collector c(buf, 4);
  c.add(hl("b", "s", "https://x/b", 200));
  c.add(hl("a", "s", "https://x/a", 100));
  c.add(hl("c", "s", "https://x/c", 300));
  c.add(hl("b again", "other", "https://x/b", 999));  // same link: dropped
  c.add(hl("d", "s", "https://x/d", 200));            // equal time goes after the earlier one
  TEST_ASSERT_EQUAL(4, c.count());
  TEST_ASSERT_EQUAL_STRING("c", buf[0].title);
  TEST_ASSERT_EQUAL_STRING("b", buf[1].title);
  TEST_ASSERT_EQUAL_STRING("d", buf[2].title);
  TEST_ASSERT_EQUAL_STRING("a", buf[3].title);
  c.add(hl("old", "s", "https://x/old", 50));  // older than everything in a full table: not kept
  TEST_ASSERT_EQUAL_STRING("a", buf[3].title);
  c.add(hl("new", "s", "https://x/new", 400));  // newest pushes the oldest out
  TEST_ASSERT_EQUAL_STRING("new", buf[0].title);
  TEST_ASSERT_EQUAL_STRING("d", buf[3].title);
  // No link: title + source is the identity.
  F::Headline b2[4];
  F::Collector c2(b2, 4);
  c2.add(hl("same", "s", "", 10));
  c2.add(hl("same", "s", "", 20));
  c2.add(hl("same", "t", "", 20));
  TEST_ASSERT_EQUAL(2, c2.count());
}

// ---------------------------------------------------------------- feeds.json
void test_feeds_json_validated() {
  const char* doc =
      "{\"v\":1,\"feeds\":[{\"name\":\"BBC\",\"url\":\"https://feeds.bbci.co.uk/news/rss.xml\"},"
      "{\"name\":\"Dup\",\"url\":\"HTTPS://FEEDS.BBCI.CO.UK/news/rss.xml\"},"
      "{\"url\":\"example.com/feed\"},"
      "{\"name\":\"Evil\",\"url\":\"javascript:alert(1)\"},"
      "{\"name\":\"Ftp\",\"url\":\"ftp://example.com/x\"},"
      "{\"name\":\"NoUrl\"},"
      "\"https://plain.example/rss\","
      "{\"name\":\"Spaces\",\"url\":\"https://a.example/with space\"},"
      "{\"name\":\"Quote \\\"q\\\" \\u00e9\",\"url\":\"http://q.example/rss\",\"extra\":[1,{\"a\":2}]}]}";
  F::Feed f[F::kMaxFeeds];
  const int n = F::parse_feeds_json(doc, strlen(doc), f, F::kMaxFeeds);
  TEST_ASSERT_EQUAL(4, n);
  TEST_ASSERT_EQUAL_STRING("BBC", f[0].name);
  TEST_ASSERT_EQUAL_STRING("https://example.com/feed", f[1].url);  // bare host gets https://
  TEST_ASSERT_EQUAL_STRING("", f[1].name);
  TEST_ASSERT_EQUAL_STRING("https://plain.example/rss", f[2].url);
  TEST_ASSERT_EQUAL_STRING("http://q.example/rss", f[3].url);
  TEST_ASSERT_EQUAL_STRING("Quote \"q\" \xC3\xA9", f[3].name);
  // Not a feeds document.
  TEST_ASSERT_EQUAL(-1, F::parse_feeds_json("[1,2]", 5, f, F::kMaxFeeds));
  TEST_ASSERT_EQUAL(-1, F::parse_feeds_json("{\"v\":1}", 7, f, F::kMaxFeeds));
  TEST_ASSERT_EQUAL(-1, F::parse_feeds_json("{\"feeds\":[{\"url\":", 17, f, F::kMaxFeeds));
  TEST_ASSERT_EQUAL(0, F::parse_feeds_json("{\"feeds\":[]}", 12, f, F::kMaxFeeds));
  (void)n;
}

void test_feeds_json_caps_at_ten_and_roundtrips() {
  std::string doc = "{\"v\":1,\"feeds\":[";
  for (int i = 0; i < 14; i++) {
    char b[96];
    snprintf(b, sizeof b, "%s{\"name\":\"F%d\",\"url\":\"https://f%d.example/rss\"}", i ? "," : "", i, i);
    doc += b;
  }
  doc += "]}";
  F::Feed f[F::kMaxFeeds];
  TEST_ASSERT_EQUAL(10, F::parse_feeds_json(doc.data(), doc.size(), f, F::kMaxFeeds));
  TEST_ASSERT_EQUAL_STRING("F9", f[9].name);
  // A URL longer than the cap is dropped, not cut.
  std::string longu = "{\"feeds\":[{\"url\":\"https://x.example/" + std::string(300, 'a') + "\"}]}";
  TEST_ASSERT_EQUAL(0, F::parse_feeds_json(longu.data(), longu.size(), f, F::kMaxFeeds));
  // Round trip through the card.
  TEST_ASSERT_TRUE(F::save_feeds(f, 10));
  F::Feed g[F::kMaxFeeds];
  TEST_ASSERT_EQUAL(10, F::load_feeds(g, F::kMaxFeeds));
  TEST_ASSERT_EQUAL_STRING(f[3].url, g[3].url);
  TEST_ASSERT_EQUAL_STRING("F3", g[3].name);
  // A corrupt file loads as no feeds.
  put("/data/feeds.json", "{not json");
  TEST_ASSERT_EQUAL(0, F::load_feeds(g, F::kMaxFeeds));
}

void test_default_feeds_created_only_when_no_list_exists() {
  F::Feed d[F::kMaxFeeds];
  const int n = F::default_feeds(d, F::kMaxFeeds);
  TEST_ASSERT_EQUAL(9, n);
  for (int i = 0; i < n; i++) {
    TEST_ASSERT_TRUE(strncmp(d[i].url, "https://", 8) == 0);
    TEST_ASSERT_TRUE(d[i].name[0] != 0);
  }
  // No file: the presets are returned and written.
  F::Feed g[F::kMaxFeeds];
  TEST_ASSERT_TRUE(!hal::fs::exists("/data/feeds.json"));
  TEST_ASSERT_EQUAL(9, F::load_feeds(g, F::kMaxFeeds));
  TEST_ASSERT_EQUAL_STRING(d[0].url, g[0].url);
  TEST_ASSERT_TRUE(hal::fs::exists("/data/feeds.json"));
  // The user empties the list: it stays empty (the file exists), the presets do not come back.
  TEST_ASSERT_TRUE(F::save_feeds(g, 0));
  TEST_ASSERT_EQUAL(0, F::load_feeds(g, F::kMaxFeeds));
  // A corrupt file is not replaced either.
  put("/data/feeds.json", "{not json");
  TEST_ASSERT_EQUAL(0, F::load_feeds(g, F::kMaxFeeds));
}

void test_url_helpers_and_list_edits() {
  char out[F::kUrlCap];
  TEST_ASSERT_TRUE(F::normalise_url("  example.com/rss  ", out, sizeof out));
  TEST_ASSERT_EQUAL_STRING("https://example.com/rss", out);
  TEST_ASSERT_TRUE(F::normalise_url("http://example.com/rss", out, sizeof out));
  TEST_ASSERT_EQUAL_STRING("http://example.com/rss", out);
  TEST_ASSERT_FALSE(F::normalise_url("", out, sizeof out));
  TEST_ASSERT_FALSE(F::normalise_url("mailto:me@example.com", out, sizeof out));
  TEST_ASSERT_FALSE(F::normalise_url("ftp://example.com", out, sizeof out));
  TEST_ASSERT_FALSE(F::normalise_url("https://", out, sizeof out));
  TEST_ASSERT_FALSE(F::normalise_url("a b", out, sizeof out));
  F::host_name("https://www.example.com:8080/rss?x=1", out, sizeof out);
  TEST_ASSERT_EQUAL_STRING("example.com", out);

  F::Feed f[F::kMaxFeeds];
  int n = 0;
  TEST_ASSERT_TRUE(F::add_feed(f, &n, "", "news.example/rss"));
  TEST_ASSERT_EQUAL_STRING("news.example", f[0].name);
  TEST_ASSERT_FALSE(F::add_feed(f, &n, "again", "https://NEWS.example/rss"));  // duplicate
  TEST_ASSERT_TRUE(F::add_feed(f, &n, "Named", "https://b.example/x"));
  TEST_ASSERT_EQUAL(2, n);
  F::remove_feed(f, &n, 0);
  TEST_ASSERT_EQUAL(1, n);
  TEST_ASSERT_EQUAL_STRING("Named", f[0].name);
  F::remove_feed(f, &n, 5);  // out of range: no-op
  TEST_ASSERT_EQUAL(1, n);
  for (int i = 0; i < 20; i++) {
    char u[48];
    snprintf(u, sizeof u, "https://g%d.example/", i);
    F::add_feed(f, &n, "", u);
  }
  TEST_ASSERT_EQUAL(F::kMaxFeeds, n);
}

// ---------------------------------------------------------------- news.json
void test_news_json_roundtrip_and_limits() {
  F::Headline h[3];
  h[0] = hl("Quote \"q\" \\ back\nline \xC3\xA9", "Src \"A\"", "https://x.example/a?b=1&c=2", T0 - 60);
  h[1] = hl("No link", "Src B", "", 0);
  h[2] = hl("Third", "", "https://x.example/3", T0);
  TEST_ASSERT_TRUE(F::save_news(h, 3, T0));
  TEST_ASSERT_TRUE(exists("/data/news.json"));
  F::Headline g[F::kMaxHeadlines];
  int n = 0;
  int64_t fetched = 0;
  TEST_ASSERT_TRUE(F::load_news(g, F::kMaxHeadlines, &n, &fetched));
  TEST_ASSERT_EQUAL(3, n);
  TEST_ASSERT_EQUAL_INT64(T0, fetched);
  TEST_ASSERT_EQUAL_STRING(h[0].title, g[0].title);
  TEST_ASSERT_EQUAL_STRING(h[0].source, g[0].source);
  TEST_ASSERT_EQUAL_STRING(h[0].link, g[0].link);
  TEST_ASSERT_EQUAL_INT64(T0 - 60, g[0].time);
  TEST_ASSERT_EQUAL_STRING("", g[1].link);
  TEST_ASSERT_EQUAL_INT64(0, g[1].time);
  // Too small a buffer is reported, not truncated.
  char tiny[40];
  TEST_ASSERT_EQUAL(0, (int)F::news_json(h, 3, T0, tiny, sizeof tiny));
  // Items without a title and non-http links are cleaned on load.
  put("/data/news.json",
      "{\"v\":1,\"fetched\":5,\"items\":[{\"title\":\"\",\"link\":\"https://a/\"},{\"title\":\"T\",\"link\":\"file:///etc/passwd\","
      "\"time\":12.0},{\"title\":\"U\",\"unknown\":{\"a\":[1,2]},\"time\":-3}]}");
  TEST_ASSERT_TRUE(F::load_news(g, F::kMaxHeadlines, &n, &fetched));
  TEST_ASSERT_EQUAL(2, n);
  TEST_ASSERT_EQUAL_STRING("", g[0].link);
  TEST_ASSERT_EQUAL_INT64(12, g[0].time);
  TEST_ASSERT_EQUAL_INT64(0, g[1].time);
  // Corrupt or wrong shape.
  put("/data/news.json", "{\"items\":[{\"title\":\"x\"");
  TEST_ASSERT_FALSE(F::load_news(g, F::kMaxHeadlines, &n, &fetched));
  put("/data/news.json", "{\"v\":1}");
  TEST_ASSERT_FALSE(F::load_news(g, F::kMaxHeadlines, &n, &fetched));
  // The cap argument limits what is read.
  F::Headline many[F::kMaxHeadlines];
  for (int i = 0; i < F::kMaxHeadlines; i++) many[i] = hl("t", "s", "https://x.example/n", T0 - i);
  TEST_ASSERT_TRUE(F::save_news(many, F::kMaxHeadlines, T0));
  TEST_ASSERT_TRUE(F::load_news(g, 7, &n, &fetched));
  TEST_ASSERT_EQUAL(7, n);
}

// ---------------------------------------------------------------- network
static const char* kU1 = "https://one.example/rss.xml";
static const char* kU2 = "https://two.example/atom.xml";

void test_fetch_feed_results() {
  join_wifi();
  fx_add(kU1, kRss);
  fx_add("https://bad.example/x", "<html>nope</html>");
  fx_add("https://gone.example/x", "oops", 404);
  fx_add("https://empty.example/x", "<rss><channel><title>E</title></channel></rss>");
  fx_flush();
  F::Feed f1;
  snprintf(f1.url, sizeof f1.url, "%s", kU1);
  F::Headline buf[F::kMaxHeadlines];
  F::Collector col(buf, F::kMaxHeadlines);
  int st = 0;
  sys::perf::reset();
  TEST_ASSERT_EQUAL(F::Err::Ok, F::fetch_feed(f1, col, &st));
  TEST_ASSERT_EQUAL(200, st);
  TEST_ASSERT_EQUAL(4, col.count());
  TEST_ASSERT_TRUE(sys::perf::boosts_started() > 0);  // fetch + parse run under a boost
  TEST_ASSERT_EQUAL_STRING("Example & Co News", buf[0].source);  // the feed's own title: no name configured
  TEST_ASSERT_EQUAL_STRING("Fish & chips win award", buf[0].title);  // newest first
  F::Feed f2;
  snprintf(f2.url, sizeof f2.url, "https://bad.example/x");
  TEST_ASSERT_EQUAL(F::Err::BadFeed, F::fetch_feed(f2, col));
  snprintf(f2.url, sizeof f2.url, "https://gone.example/x");
  TEST_ASSERT_EQUAL(F::Err::Http, F::fetch_feed(f2, col, &st));
  TEST_ASSERT_EQUAL(404, st);
  snprintf(f2.url, sizeof f2.url, "https://empty.example/x");
  TEST_ASSERT_EQUAL(F::Err::BadFeed, F::fetch_feed(f2, col));
  snprintf(f2.url, sizeof f2.url, "https://unserved.example/x");
  TEST_ASSERT_EQUAL(F::Err::Offline, F::fetch_feed(f2, col));
  snprintf(f2.url, sizeof f2.url, "not a url");
  TEST_ASSERT_EQUAL(F::Err::BadFeed, F::fetch_feed(f2, col));
  TEST_ASSERT_EQUAL(4, col.count());  // failures added nothing
}

void test_fetch_feed_cuts_at_512k_and_keeps_what_it_read() {
  join_wifi();
  // About 700 KB: 3 stories up front, then padding inside a comment, then 3 more stories past the cap.
  std::string doc = "<rss><channel><title>Huge</title>";
  for (int i = 0; i < 3; i++) {
    char b[160];
    snprintf(b, sizeof b, "<item><title>Early %d</title><link>https://huge.example/e%d</link><pubDate>Fri, 13 Nov 2026 0%d:00:00 GMT</pubDate></item>", i, i, i + 1);
    doc += b;
  }
  doc += "<!--" + std::string(700 * 1024, 'x') + "-->";
  for (int i = 0; i < 3; i++) {
    char b[160];
    snprintf(b, sizeof b, "<item><title>Late %d</title><link>https://huge.example/l%d</link></item>", i, i);
    doc += b;
  }
  doc += "</channel></rss>";
  TEST_ASSERT_TRUE(doc.size() > F::kMaxFeedBytes);
  fx_add(kU1, doc);
  fx_flush();
  F::Feed f1;
  snprintf(f1.url, sizeof f1.url, "%s", kU1);
  F::Headline buf[F::kMaxHeadlines];
  F::Collector col(buf, F::kMaxHeadlines);
  TEST_ASSERT_EQUAL(F::Err::Ok, F::fetch_feed(f1, col));
  TEST_ASSERT_EQUAL(3, col.count());  // the late stories are past the cap
  // A feed with nothing readable before the cap is TooLarge.
  std::string junk = "<rss>" + std::string(600 * 1024, ' ') + "<channel><item><title>x</title></item></channel></rss>";
  fx_add("https://junk.example/x", junk);
  fx_flush();
  F::Feed f2;
  snprintf(f2.url, sizeof f2.url, "https://junk.example/x");
  TEST_ASSERT_EQUAL(F::Err::TooLarge, F::fetch_feed(f2, col));
}

void test_refresh_merges_names_and_saves() {
  join_wifi();
  fx_add(kU1, kRss);
  fx_add(kU2, kAtom);
  fx_flush();
  F::Feed fl[2];
  snprintf(fl[0].url, sizeof fl[0].url, "%s", kU1);
  snprintf(fl[0].name, sizeof fl[0].name, "Example");  // configured name wins over the feed title
  snprintf(fl[1].url, sizeof fl[1].url, "%s", kU2);     // no name: the feed's own title
  F::Headline buf[F::kMaxHeadlines];
  int n = 0;
  int64_t fetched = 0;
  F::Report rep;
  TEST_ASSERT_EQUAL(F::Err::Ok, F::refresh(fl, 2, buf, F::kMaxHeadlines, &n, &fetched, &rep));
  TEST_ASSERT_EQUAL(6, n);
  TEST_ASSERT_EQUAL(2, rep.ok);
  TEST_ASSERT_EQUAL(0, rep.failed);
  TEST_ASSERT_EQUAL_INT64(T0, fetched);
  // newest first: Atom 2.0 (06:00Z), RSS fish (08:30Z) is newer, Atom 2.0 at 06:00, RSS cafe 04:00, Atom second, RSS guid
  TEST_ASSERT_EQUAL_STRING("Fish & chips win award", buf[0].title);
  TEST_ASSERT_EQUAL_STRING("Example", buf[0].source);
  TEST_ASSERT_EQUAL_STRING("Release 2.0 is out", buf[1].title);
  TEST_ASSERT_EQUAL_STRING("Atom Blog", buf[1].source);
  TEST_ASSERT_EQUAL_STRING("Bad link", buf[5].title);  // no date sorts last
  F::Headline disk[F::kMaxHeadlines];
  int dn = 0;
  TEST_ASSERT_TRUE(F::load_news(disk, F::kMaxHeadlines, &dn, &fetched));
  TEST_ASSERT_EQUAL(6, dn);
  TEST_ASSERT_EQUAL_STRING(buf[1].link, disk[1].link);
}

void test_refresh_partial_and_total_failure() {
  join_wifi();
  fx_add(kU1, kRss);
  fx_add(kU2, "gone", 500);
  fx_flush();
  F::Feed fl[2];
  snprintf(fl[0].url, sizeof fl[0].url, "%s", kU1);
  snprintf(fl[1].url, sizeof fl[1].url, "%s", kU2);
  snprintf(fl[1].name, sizeof fl[1].name, "Two");
  F::Headline buf[F::kMaxHeadlines];
  int n = 0;
  int64_t fetched = 0;
  F::Report rep;
  TEST_ASSERT_EQUAL(F::Err::Ok, F::refresh(fl, 2, buf, F::kMaxHeadlines, &n, &fetched, &rep));
  TEST_ASSERT_EQUAL(4, n);
  TEST_ASSERT_EQUAL(1, rep.failed);
  TEST_ASSERT_EQUAL(F::Err::Http, rep.first_error);
  TEST_ASSERT_EQUAL_STRING("Two", rep.failed_name);
  std::string saved;
  TEST_ASSERT_TRUE(get("/data/news.json", saved));
  // Everything failing leaves the saved file alone.
  fx_add(kU1, "x", 503);
  fx_flush();
  TEST_ASSERT_EQUAL(F::Err::Http, F::refresh(fl, 2, buf, F::kMaxHeadlines, &n, &fetched, &rep));
  TEST_ASSERT_EQUAL(2, rep.failed);
  std::string after;
  TEST_ASSERT_TRUE(get("/data/news.json", after));
  TEST_ASSERT_EQUAL_STRING(saved.c_str(), after.c_str());
  TEST_ASSERT_EQUAL(F::Err::NoFeeds, F::refresh(fl, 0, buf, F::kMaxHeadlines, &n, &fetched, &rep));
}

// ---------------------------------------------------------------- screens
static void k(Key key, bool held = false) { sh::stack().top()->key(key, held); }
static void settle() {  // draw the busy frame, then let the job run
  sh::stack().top()->draw();
  if (sh::stack().top()->tick) sh::stack().top()->tick();
}

// Keyboard driving (as test_focus): the key sequence that reaches a character on a fresh keyboard, press it, walk back.
template <typename P>
static std::vector<Key> path_to(P pred) {
  ui::Keyboard probe;
  probe.open("x", "", 63, true);
  for (int row = 0; row < 8; row++) {
    ui::Keyboard r = probe;
    for (int col = 0; col < 16; col++) {
      if (pred(r)) {
        std::vector<Key> keys;
        for (int i = 0; i < row; i++) keys.push_back(Key::Next);
        for (int i = 0; i < col; i++) keys.push_back(Key::Right);
        return keys;
      }
      r.key(Key::Right);
    }
    probe.key(Key::Next);
  }
  TEST_FAIL_MESSAGE("key not found on the keyboard");
  return {};
}
static void type(const char* text) {
  for (const char* c = text; *c; c++) {
    const std::vector<Key> keys = path_to([&](ui::Keyboard& kb) {
      ui::Keyboard t = kb;
      t.key(Key::Ok);
      return strlen(t.text()) == 1 && t.text()[0] == *c;
    });
    for (Key key : keys) k(key);
    k(Key::Ok);
    for (size_t i = 0; i < keys.size(); i++) k(keys[i] == Key::Next ? Key::Prev : Key::Left);
  }
}
static void submit_keyboard() {
  const std::vector<Key> keys = path_to([](ui::Keyboard& kb) {
    ui::Keyboard t = kb;
    return t.key(Key::Ok) == ui::Keyboard::Result::Submit;
  });
  for (Key key : keys) k(key);
  k(Key::Ok);
}
static void open_news() {
  sh::push(&sh::home_screen);
  sh::push(&nw::news_screen);
}
static void seed_news(int n, int64_t newest_age_s = 600) {
  std::vector<F::Headline> v;
  static const char* kT[] = {"Parliament passes the long awaited transport bill after a marathon overnight session",
                             "Fish & chips win award", "Tiny startup unveils a paper thin e-reader",
                             "Storm closes coastal roads", "Local library to stay open on Sundays",
                             "New tide tables published", "Harbor festival returns in June", "Ferry timetable changes"};
  static const char* kS[] = {"Example & Co News", "Atom Blog", "RDF Feed", "Harbor Gazette"};
  for (int i = 0; i < n; i++) {
    char link[64];
    snprintf(link, sizeof link, "https://news.example/story/%d", i);
    v.push_back(hl(kT[i % 8], kS[i % 4], i == 3 ? "" : link, T0 - newest_age_s - i * 5400));
  }
  TEST_ASSERT_TRUE(F::save_news(v.data(), n, T0 - 300));
}
static void seed_feeds() {
  F::Feed f[2];
  snprintf(f[0].name, sizeof f[0].name, "Example & Co News");
  snprintf(f[0].url, sizeof f[0].url, "%s", kU1);
  snprintf(f[1].url, sizeof f[1].url, "%s", kU2);
  TEST_ASSERT_TRUE(F::save_feeds(f, 2));
}

void test_screen_list_golden_open_and_scroll() {
  seed_feeds();
  seed_news(8);
  open_news();
  TEST_ASSERT_EQUAL(8, nw::count());
  TEST_ASSERT_EQUAL(1, nw::selected());  // straight to the first story
  sh::stack().top()->draw();
  check_golden("news_list");
  k(Key::Next);
  TEST_ASSERT_EQUAL(2, nw::selected());
  k(Key::Prev);
  k(Key::Prev);
  TEST_ASSERT_EQUAL(0, nw::selected());  // the Refresh row
  k(Key::Prev);
  TEST_ASSERT_EQUAL(9, nw::selected());  // wraps to Manage feeds
  sh::stack().top()->draw();
  check_golden("news_scrolled");
  k(Key::Next);
  k(Key::Next);
  TEST_ASSERT_EQUAL(1, nw::selected());
  // Ok opens the story in the Browser by its link.
  k(Key::Ok);
  TEST_ASSERT_TRUE(sh::stack().top() == &apps::browser::browser_screen);
  TEST_ASSERT_EQUAL_STRING("https://news.example/story/0", apps::browser::url());
  k(Key::Back);  // the Browser's Back leaves it from an empty history
  while (sh::stack().top() == &apps::browser::browser_screen) k(Key::Back);
  TEST_ASSERT_TRUE(sh::stack().top() == &nw::news_screen);
  TEST_ASSERT_EQUAL(1, nw::selected());  // kept
  TEST_ASSERT_EQUAL(8, nw::count());
}

void test_screen_story_without_link() {
  seed_feeds();
  seed_news(8);
  open_news();
  k(Key::Next);
  k(Key::Next);
  k(Key::Next);
  TEST_ASSERT_EQUAL(4, nw::selected());  // story 3 has no link
  k(Key::Ok);
  TEST_ASSERT_TRUE(sh::stack().top() == &nw::news_screen);
  TEST_ASSERT_EQUAL_STRING("This story has no link", nw::message());
}

void test_screen_no_feeds_no_news() {
  put("/data/feeds.json", "{\"v\":1,\"feeds\":[]}\n");  // the user emptied the list (a missing file would get the presets)
  open_news();
  TEST_ASSERT_EQUAL(0, nw::feed_count());
  sh::stack().top()->draw();
  check_golden("news_nofeeds");
  k(Key::Ok);  // goes to Manage feeds
  TEST_ASSERT_TRUE(sh::stack().top() == &nw::feeds_screen);
  k(Key::Back);
  TEST_ASSERT_TRUE(sh::stack().top() == &nw::news_screen);
  TEST_ASSERT_EQUAL(0, (int)hal::host::net_calls().size());
}

void test_fresh_card_news_screen_offers_the_preset_feeds() {
  open_news();  // no feeds.json yet
  TEST_ASSERT_EQUAL(9, nw::feed_count());
  F::Feed f[F::kMaxFeeds];
  TEST_ASSERT_EQUAL(9, F::load_feeds(f, F::kMaxFeeds));  // and the file now exists
}

void test_screen_feeds_but_no_news_yet() {
  seed_feeds();
  open_news();
  TEST_ASSERT_EQUAL(0, nw::count());
  TEST_ASSERT_EQUAL(0, nw::selected());
  sh::stack().top()->draw();
  check_golden("news_nonews");
}

void test_screen_refresh_over_wifi() {
  seed_feeds();
  fx_add(kU1, kRss);
  fx_add(kU2, kAtom);
  fx_flush();
  join_wifi();
  open_news();
  TEST_ASSERT_EQUAL(0, nw::selected());
  k(Key::Ok);
  TEST_ASSERT_TRUE(nw::busy());
  sh::stack().top()->draw();
  check_golden("news_busy");
  settle();
  TEST_ASSERT_FALSE(nw::busy());
  TEST_ASSERT_EQUAL(6, nw::count());
  TEST_ASSERT_EQUAL_STRING("", nw::message());
  TEST_ASSERT_EQUAL(1, nw::selected());
  TEST_ASSERT_EQUAL_STRING("Fish & chips win award", nw::headline_title(0));
  TEST_ASSERT_TRUE(exists("/data/news.json"));
  TEST_ASSERT_EQUAL(0, sys::radio::wifi_refs());  // the radio was released
}

void test_screen_refresh_partial_and_failure_keep_saved_list() {
  seed_feeds();
  seed_news(5);
  fx_add(kU1, kRss);
  fx_add(kU2, "x", 500);
  fx_flush();
  join_wifi();
  open_news();
  k(Key::Prev);  // wraps from 1 .. to 0? selection 1 -> 0
  TEST_ASSERT_EQUAL(0, nw::selected());
  k(Key::Ok);
  settle();
  TEST_ASSERT_EQUAL(4, nw::count());
  TEST_ASSERT_EQUAL_STRING("1 of 2 feeds failed", nw::message());
  // Now everything fails: the saved list (4 stories) comes back, with the error shown.
  fx_add(kU1, "x", 503);
  fx_flush();
  k(Key::Prev);  // back to the Refresh row
  k(Key::Ok);
  settle();
  TEST_ASSERT_EQUAL(4, nw::count());
  TEST_ASSERT_TRUE(strstr(nw::message(), "The feed returned an error") != nullptr);
  TEST_ASSERT_EQUAL_STRING("Fish & chips win award", nw::headline_title(0));
}

void test_screen_refresh_without_wifi_or_card_or_feeds() {
  seed_feeds();
  seed_news(3);
  hal::net::wifi_off();
  hal::host::net_set_wifi_on_ok(false);
  open_news();
  k(Key::Prev);
  k(Key::Ok);
  settle();
  TEST_ASSERT_EQUAL(3, nw::count());  // the saved list stays
  TEST_ASSERT_NOT_EQUAL(0, (int)strlen(nw::message()));
  TEST_ASSERT_EQUAL(0, (int)hal::host::net_calls().size());
  // No card.
  hal::fs::unmount();
  nw::reset();
  open_news();
  sh::stack().top()->draw();  // the card-state screen
  TEST_ASSERT_EQUAL(0, nw::count());
}

void test_screen_feeds_add_and_delete() {
  seed_feeds();
  open_news();
  TEST_ASSERT_EQUAL(2, nw::feed_count());
  sh::push(&nw::feeds_screen);
  TEST_ASSERT_EQUAL(2, nw::feed_count());
  sh::stack().top()->draw();
  check_golden("news_feeds");
  // Add: the keyboard starts at "https://"; typing letters gives https://abc
  k(Key::Ok);
  TEST_ASSERT_TRUE(nw::feeds_phase() == nw::FeedsPhase::Entry);
  sh::stack().top()->draw();
  check_golden("news_feeds_entry");
  // Submit with just the prefix is refused.
  submit_keyboard();
  TEST_ASSERT_TRUE(strlen(nw::feeds_message()) > 0);  // "That is not a web address"
  TEST_ASSERT_EQUAL(2, nw::feed_count());
  TEST_ASSERT_TRUE(nw::feeds_phase() == nw::FeedsPhase::Entry);  // stays on the keyboard
  // Type a bare host: it becomes https://abc, named after its host, and is saved.
  k(Key::Back);  // a fresh keyboard has the focus at the first key again
  TEST_ASSERT_TRUE(nw::feeds_phase() == nw::FeedsPhase::List);
  k(Key::Ok);
  type("abc");
  submit_keyboard();
  TEST_ASSERT_TRUE(nw::feeds_phase() == nw::FeedsPhase::List);
  TEST_ASSERT_EQUAL(3, nw::feed_count());
  TEST_ASSERT_EQUAL_STRING("Feed added", nw::feeds_message());
  TEST_ASSERT_EQUAL(3, nw::feeds_selected());
  {
    F::Feed f[F::kMaxFeeds];
    TEST_ASSERT_EQUAL(3, F::load_feeds(f, F::kMaxFeeds));
    TEST_ASSERT_EQUAL_STRING("https://abc", f[2].url);
    TEST_ASSERT_EQUAL_STRING("abc", f[2].name);
  }
  // The same address again is refused.
  k(Key::Prev);
  k(Key::Prev);
  k(Key::Prev);
  TEST_ASSERT_EQUAL(0, nw::feeds_selected());
  k(Key::Ok);
  type("abc");
  submit_keyboard();
  TEST_ASSERT_EQUAL(3, nw::feed_count());
  TEST_ASSERT_TRUE(strstr(nw::feeds_message(), "already") != nullptr);
  // Delete the second feed through the dialog.
  k(Key::Next);
  k(Key::Next);
  TEST_ASSERT_EQUAL(2, nw::feeds_selected());
  k(Key::Ok);
  TEST_ASSERT_TRUE(nw::feeds_phase() == nw::FeedsPhase::Menu);
  sh::stack().top()->draw();
  check_golden("news_feeds_menu");
  k(Key::Back);  // cancel
  TEST_ASSERT_EQUAL(3, nw::feed_count());
  k(Key::Ok);
  k(Key::Left);  // Delete is left of Cancel
  k(Key::Ok);
  TEST_ASSERT_EQUAL(2, nw::feed_count());
  TEST_ASSERT_EQUAL_STRING("Feed removed", nw::feeds_message());
  F::Feed f[F::kMaxFeeds];
  TEST_ASSERT_EQUAL(2, F::load_feeds(f, F::kMaxFeeds));
  TEST_ASSERT_EQUAL_STRING(kU1, f[0].url);
  TEST_ASSERT_EQUAL_STRING("https://abc", f[1].url);
}

void test_screen_feeds_list_full_and_pushed_file() {
  // Harbor pushes a file with a bad entry and a duplicate: the screen shows the valid ones only.
  put("/data/feeds.json",
      "{\"v\":1,\"feeds\":[{\"name\":\"A\",\"url\":\"https://a.example/rss\"},{\"url\":\"gopher://x\"},"
      "{\"name\":\"A2\",\"url\":\"https://a.example/rss\"}]}");
  open_news();
  sh::push(&nw::feeds_screen);
  TEST_ASSERT_EQUAL(1, nw::feed_count());
  // Ten feeds: Add feed says the list is full.
  std::string doc = "{\"feeds\":[";
  for (int i = 0; i < 10; i++) {
    char b[80];
    snprintf(b, sizeof b, "%s{\"url\":\"https://f%d.example/\"}", i ? "," : "", i);
    doc += b;
  }
  doc += "]}";
  put("/data/feeds.json", doc);
  k(Key::Back);
  sh::push(&nw::feeds_screen);
  TEST_ASSERT_EQUAL(10, nw::feed_count());
  k(Key::Ok);
  TEST_ASSERT_TRUE(nw::feeds_phase() == nw::FeedsPhase::List);
  TEST_ASSERT_TRUE(strstr(nw::feeds_message(), "full") != nullptr);
  TEST_ASSERT_TRUE(sh::stack().top() == &nw::feeds_screen);
}

void test_blocks_are_freed_on_leave() {
  seed_feeds();
  seed_news(8);
  sh::push(&sh::home_screen);  // Home keeps its own blocks
  const uint32_t before = hal::power::psram_free();
  sh::push(&nw::news_screen);
  TEST_ASSERT_TRUE(hal::power::psram_free() < before);  // held while the screen is open
  sh::push(&nw::feeds_screen);
  k(Key::Back);
  k(Key::Back);
  TEST_ASSERT_EQUAL_UINT32(before, hal::power::psram_free());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_rss_items);
  RUN_TEST(test_atom_entries);
  RUN_TEST(test_rss1_rdf);
  RUN_TEST(test_chunk_boundaries_do_not_matter);
  RUN_TEST(test_tolerance);
  RUN_TEST(test_not_a_feed_and_future_dates);
  RUN_TEST(test_item_cap_stops_the_parser);
  RUN_TEST(test_depth_and_long_text_are_bounded);
  RUN_TEST(test_dates);
  RUN_TEST(test_collector_orders_caps_and_dedupes);
  RUN_TEST(test_feeds_json_validated);
  RUN_TEST(test_feeds_json_caps_at_ten_and_roundtrips);
  RUN_TEST(test_url_helpers_and_list_edits);
  RUN_TEST(test_news_json_roundtrip_and_limits);
  RUN_TEST(test_fetch_feed_results);
  RUN_TEST(test_fetch_feed_cuts_at_512k_and_keeps_what_it_read);
  RUN_TEST(test_refresh_merges_names_and_saves);
  RUN_TEST(test_refresh_partial_and_total_failure);
  RUN_TEST(test_screen_list_golden_open_and_scroll);
  RUN_TEST(test_screen_story_without_link);
  RUN_TEST(test_screen_no_feeds_no_news);
  RUN_TEST(test_fresh_card_news_screen_offers_the_preset_feeds);
  RUN_TEST(test_screen_feeds_but_no_news_yet);
  RUN_TEST(test_screen_refresh_over_wifi);
  RUN_TEST(test_screen_refresh_partial_and_failure_keep_saved_list);
  RUN_TEST(test_screen_refresh_without_wifi_or_card_or_feeds);
  RUN_TEST(test_default_feeds_created_only_when_no_list_exists);
  RUN_TEST(test_screen_feeds_add_and_delete);
  RUN_TEST(test_screen_feeds_list_full_and_pushed_file);
  RUN_TEST(test_blocks_are_freed_on_leave);
  return UNITY_END();
}
