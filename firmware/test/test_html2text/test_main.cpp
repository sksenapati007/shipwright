// test_html2text (Phase 5, task 5D): HTML to text with link numbering. Fixture pages to expected text and .lnk,
// dropped elements, unclosed tags, entities (named, decimal, hex), Latin-1, chunk-boundary independence, input cap.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <unity.h>

#include "text/entities.h"
#include "text/html2text.h"

void setUp() {}
void tearDown() {}

static std::string slurp(const char* path) {
  FILE* f = fopen(path, "rb");
  TEST_ASSERT_NOT_NULL_MESSAGE(f, path);
  std::string s;
  char b[4096];
  size_t n;
  while ((n = fread(b, 1, sizeof b, f)) > 0) s.append(b, n);
  fclose(f);
  return s;
}

static bool sink(void* ctx, const char* p, size_t n) {
  ((std::string*)ctx)->append(p, n);
  return true;
}

struct Out {
  std::string text, title, links;
  bool truncated = false;
};

// chunk = 0: whole buffer in one call.
static Out convert(const std::string& html, const char* base = "https://example.com/news/", size_t chunk = 0) {
  Out o;
  text::Html2Text h(base, sink, &o.text);
  const uint8_t* p = (const uint8_t*)html.data();
  if (chunk == 0) chunk = html.size() ? html.size() : 1;
  for (size_t i = 0; i < html.size(); i += chunk) h.feed(p + i, html.size() - i < chunk ? html.size() - i : chunk);
  h.finish();
  o.title = h.title();
  o.links = h.links_text();
  o.truncated = h.truncated();
  return o;
}

void test_fixture_page_to_text_and_links() {
  const Out o = convert(slurp("test/fixtures/web/article.html"));
  TEST_ASSERT_EQUAL_STRING(slurp("test/fixtures/web/article.txt").c_str(), o.text.c_str());
  TEST_ASSERT_EQUAL_STRING(slurp("test/fixtures/web/article.lnk").c_str(), o.links.c_str());
  TEST_ASSERT_EQUAL_STRING("Harbor News & Notes", o.title.c_str());
}

void test_script_style_nav_and_comments_are_dropped() {
  const Out o = convert(
      "<body><script>var x = '<p>hidden</p>';</script><style>p{}</style><nav>menu <a href='/m'>m</a><nav>inner</nav>"
      "still menu</nav><!-- <b>gone</b> -->shown<noscript>no</noscript><svg><text>s</text></svg></body>");
  TEST_ASSERT_EQUAL_STRING("shown\n", o.text.c_str());
  TEST_ASSERT_EQUAL_STRING("", o.links.c_str());  // links inside nav are not numbered
}

void test_links_numbered_and_resolved() {
  const Out o = convert(
      "<p><a href='a.html'>one</a> <a href=\"/b?x=1&amp;y=2#f\">two</a> <a href=a.html>again</a> "
      "<a href='javascript:void(0)'>js</a> <a href='mailto:x@y.z'>mail</a> <a href='#top'>top</a> "
      "<a href='//cdn.example.net/c'>three</a> <a name=x>anchor</a></p>");
  TEST_ASSERT_EQUAL_STRING("one [1] two [2] again [1] js mail top three [3] anchor\n", o.text.c_str());
  TEST_ASSERT_EQUAL_STRING(
      "https://example.com/news/a.html\nhttps://example.com/b?x=1&y=2\nhttps://cdn.example.net/c\n", o.links.c_str());
}

void test_unclosed_tags_and_truncated_input() {
  TEST_ASSERT_EQUAL_STRING("Hello wor\n", convert("<p>Hello <b>wor").text.c_str());
  TEST_ASSERT_EQUAL_STRING("text\n", convert("<div><span>text").text.c_str());
  TEST_ASSERT_EQUAL_STRING("foo\n", convert("<p>foo <a href=").text.c_str());           // cut inside a tag
  TEST_ASSERT_EQUAL_STRING("foo\n", convert("<p>foo<!-- never closed").text.c_str());   // cut inside a comment
  TEST_ASSERT_EQUAL_STRING("foo\n", convert("<p>foo<script>var a = 1;").text.c_str());  // cut inside a script
  TEST_ASSERT_EQUAL_STRING("a < b\n", convert("<p>a < b").text.c_str());                // '<' that is not a tag
  Out o = convert("<p>see <a href='/x'>open anchor");
  TEST_ASSERT_EQUAL_STRING("see open anchor [1]\n", o.text.c_str());  // an open anchor closes at the end
  TEST_ASSERT_EQUAL_STRING("<p>\n", convert("<p>&lt;p&gt;").text.c_str());
  TEST_ASSERT_EQUAL_STRING("", convert("").text.c_str());
  TEST_ASSERT_EQUAL_STRING("a &\n", convert("<p>a &amp").text.c_str());  // trailing reference without ';'
}

void test_entities() {
  TEST_ASSERT_EQUAL_UINT32('&', text::entity_codepoint("amp", 3));
  TEST_ASSERT_EQUAL_UINT32(0xE9, text::entity_codepoint("eacute", 6));
  TEST_ASSERT_EQUAL_UINT32(0x2014, text::entity_codepoint("mdash", 5));
  TEST_ASSERT_EQUAL_UINT32(65, text::entity_codepoint("#65", 3));
  TEST_ASSERT_EQUAL_UINT32(0x1F600, text::entity_codepoint("#x1F600", 7));
  TEST_ASSERT_EQUAL_UINT32(0x20AC, text::entity_codepoint("#128", 4));  // Windows-1252 euro, like browsers
  TEST_ASSERT_EQUAL_UINT32(text::REPLACEMENT, text::entity_codepoint("#0", 2));
  TEST_ASSERT_EQUAL_UINT32(text::REPLACEMENT, text::entity_codepoint("#xD800", 6));
  TEST_ASSERT_EQUAL_UINT32(text::REPLACEMENT, text::entity_codepoint("#99999999999", 12));
  TEST_ASSERT_EQUAL_UINT32(0, text::entity_codepoint("nosuch", 6));
  TEST_ASSERT_EQUAL_UINT32(0, text::entity_codepoint("#x", 2));
  TEST_ASSERT_EQUAL_UINT32(0, text::entity_codepoint("", 0));
  TEST_ASSERT_EQUAL_UINT32(0, text::entity_codepoint("amp ", 4));
  char b[4];
  TEST_ASSERT_EQUAL(3, (int)text::utf8_encode(0x20AC, b));
  TEST_ASSERT_EQUAL_HEX8(0xE2, (uint8_t)b[0]);
  std::string s = "a&amp;b &#65;&#x42; &bogus; &lt";
  text::decode_entities(s);
  TEST_ASSERT_EQUAL_STRING("a&b AB &bogus; &lt", s.c_str());
  TEST_ASSERT_EQUAL_STRING("1 < 2 > 0 \" '  .\n",  // nbsp is a plain space that does not collapse
                           convert("<p>1 &lt; 2 &gt; 0 &quot; &apos; &nbsp;.").text.c_str());
  TEST_ASSERT_EQUAL_STRING("\xE2\x82\xAC \xE2\x82\xAC \xF0\x9F\x98\x80\n",
                           convert("<p>&euro; &#8364; &#x1F600;").text.c_str());
  TEST_ASSERT_EQUAL_STRING("AT&T R&D &x &\n", convert("<p>AT&T R&D &x &").text.c_str());
}

void test_latin1_is_converted() {
  const Out declared = convert(
      "<html><head><meta http-equiv=\"Content-Type\" content=\"text/html; charset=ISO-8859-1\"></head>"
      "<body>caf\xE9 \x93q\x94 na\xEF" "ve \xC3\xA9</body></html>");
  // the declared charset makes every byte Latin-1/1252, including the two bytes that would be UTF-8
  TEST_ASSERT_EQUAL_STRING("caf\xC3\xA9 \xE2\x80\x9Cq\xE2\x80\x9D na\xC3\xAFve \xC3\x83\xC2\xA9\n", declared.text.c_str());
  const Out charset_attr = convert("<meta charset=windows-1252><p>d\xE9j\xE0");
  TEST_ASSERT_EQUAL_STRING("d\xC3\xA9j\xC3\xA0\n", charset_attr.text.c_str());
  // no declaration: bytes that are not valid UTF-8 are read as Latin-1, valid UTF-8 stays
  const Out guessed = convert("<p>caf\xE9 au lait, \xC3\xA9t\xC3\xA9, \xE9");
  TEST_ASSERT_EQUAL_STRING("caf\xC3\xA9 au lait, \xC3\xA9t\xC3\xA9, \xC3\xA9\n", guessed.text.c_str());
  const Out cut = convert("<p>x\xC3");  // lead byte cut by the end of input
  TEST_ASSERT_EQUAL_STRING("x\xC3\x83\n", cut.text.c_str());
  const Out u8 = convert("<meta charset=utf-8><p>\xC3\xA9");
  TEST_ASSERT_EQUAL_STRING("\xC3\xA9\n", u8.text.c_str());
}

void test_feed_boundaries_do_not_change_the_output() {
  std::string pages[3] = {slurp("test/fixtures/web/article.html"), slurp("test/fixtures/web/long.html"),
                          "<meta charset=iso-8859-1><p>caf\xE9 &am" "p; <a hr" "ef='/x?a=1&amp;b=2'>l" "ink</a> \xE9"};
  for (const std::string& html : pages) {
    const Out whole = convert(html);
    size_t sizes[6] = {1, 2, 3, 7, 64, 100};
    for (size_t chunk : sizes) {
      const Out o = convert(html, "https://example.com/news/", chunk);
      TEST_ASSERT_EQUAL_STRING(whole.text.c_str(), o.text.c_str());
      TEST_ASSERT_EQUAL_STRING(whole.links.c_str(), o.links.c_str());
      TEST_ASSERT_EQUAL_STRING(whole.title.c_str(), o.title.c_str());
    }
  }
}

void test_plain_text_is_not_parsed() {
  const Out o = convert("Line one\nLine  two\n\nLine <3 &amp; stays");
  // tags and entities stay as typed; each line is a paragraph (see Html2Text::brk)
  TEST_ASSERT_EQUAL_STRING("Line one\n\nLine  two\n\nLine <3 &amp; stays\n", o.text.c_str());
}

void test_pre_block_keeps_spacing() {
  const Out o = convert("<p>before<pre>a  b\n\n   c\n</pre>after");
  TEST_ASSERT_EQUAL_STRING("before\n\na  b\n\n   c\n\nafter\n", o.text.c_str());
}

void test_input_cap_is_one_mebibyte() {
  TEST_ASSERT_EQUAL((int)(1024 * 1024), (int)text::Html2Text::INPUT_CAP);
  std::string out;
  text::Html2Text h("https://example.com/", sink, &out);
  const std::string chunk = "<p>word word word word</p>\n";  // 27 bytes
  size_t fed = 0;
  bool ok = true;
  while (ok && fed < 2 * 1024 * 1024) {
    ok = h.feed((const uint8_t*)chunk.data(), chunk.size());
    fed += chunk.size();
  }
  h.finish();
  TEST_ASSERT_FALSE(ok);
  TEST_ASSERT_TRUE(h.truncated());
  TEST_ASSERT_TRUE(fed < 1024 * 1024 + 2 * chunk.size());  // stopped at the cap, not at 2 MiB
  TEST_ASSERT_TRUE(out.size() > 500 * 1024 && out.size() < 1024 * 1024);
  // a smaller cap given explicitly
  std::string out2;
  text::Html2Text h2(nullptr, sink, &out2, 10);
  TEST_ASSERT_FALSE(h2.feed((const uint8_t*)"<p>abcdefghijklmnop</p>", 23));
  h2.finish();
  TEST_ASSERT_EQUAL_STRING("abcdefg\n", out2.c_str());
}

static bool refuse(void*, const char*, size_t) { return false; }
void test_sink_refusal_stops_feeding() {
  text::Html2Text h("https://example.com/", refuse, nullptr);
  std::string big(2000, 'x');
  big = "<p>" + big;
  TEST_ASSERT_FALSE(h.feed((const uint8_t*)big.data(), big.size()));
}

void test_blocks_lists_and_tables() {
  const Out o = convert(
      "<h2>Head</h2><p>one</p><p>two<br>three<br><br>four</p><table><tr><td>a<td>b<tr><td>c<td>d</table>"
      "<ol><li>x</li><li>y</li></ol><hr>end");
  TEST_ASSERT_EQUAL_STRING("Head\n\none\n\ntwo\n\nthree\n\nfour\n\na b\n\nc d\n\n- x\n\n- y\n\n--------\n\nend\n", o.text.c_str());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_fixture_page_to_text_and_links);
  RUN_TEST(test_script_style_nav_and_comments_are_dropped);
  RUN_TEST(test_links_numbered_and_resolved);
  RUN_TEST(test_unclosed_tags_and_truncated_input);
  RUN_TEST(test_entities);
  RUN_TEST(test_latin1_is_converted);
  RUN_TEST(test_feed_boundaries_do_not_change_the_output);
  RUN_TEST(test_plain_text_is_not_parsed);
  RUN_TEST(test_pre_block_keeps_spacing);
  RUN_TEST(test_input_cap_is_one_mebibyte);
  RUN_TEST(test_sink_refusal_stops_feeding);
  RUN_TEST(test_blocks_lists_and_tables);
  return UNITY_END();
}
