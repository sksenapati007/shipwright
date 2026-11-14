// Streaming HTML to plain text for the browser (plan 5, Phase 5, task 5D; cache format of plan 2.9).
// Bytes go in through feed() in chunks of any size; UTF-8 text with inline "[n]" link markers comes out through a sink.
// The result does not depend on where the chunk boundaries fall: the tokenizer is a one-codepoint-at-a-time state
// machine and the byte decoder keeps its pending bytes across calls.
//
// Dropped: script, style, nav, noscript, svg, template, iframe, select (content and all). The <title> is captured
// (title()) and not emitted. Links: every <a href> that resolves to an http(s) URL against `base` gets a number in
// order of first use ([1], [2]...), shown after the anchor text; anchors with no text, fragment-only links, mailto:
// and javascript: are not numbered. Bodies that do not start with '<' are treated as plain text (kept verbatim).
// Encoding: UTF-8; a byte sequence that is not valid UTF-8 is read as Windows-1252, and a meta charset of
// ISO-8859-1 / windows-1252 switches everything after it to Windows-1252.
// Portable: no HAL, no Arduino.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

#include "budget.h"

namespace text {

class Html2Text {
 public:
  using Sink = bool (*)(void* ctx, const char* p, size_t n);  // return false to stop

  static constexpr size_t INPUT_CAP = budget::BROWSER_HTML_BUFFER;  // 1 MiB of input; the rest is ignored
  static constexpr int MAX_LINKS = 500;
  static constexpr size_t TITLE_MAX = 95;

  // `base` is the absolute URL the page was fetched from (relative links resolve against it); may be null.
  Html2Text(const char* base, Sink sink, void* ctx, size_t max_input = INPUT_CAP);

  // False once the sink refused data or the input cap was hit (the rest is ignored).
  bool feed(const uint8_t* p, size_t n);
  // Flushes pending state: closes an open link, ends the text with one newline, drains the output buffer.
  void finish();

  const std::string& title() const { return title_; }
  int link_count() const { return (int)links_.size(); }
  const std::string& link(int i) const { return links_[(size_t)i]; }  // 0-based; the marker shows i + 1
  // One absolute URL per line (the .lnk file).
  std::string links_text() const;
  bool truncated() const { return truncated_; }

 private:
  enum class St : uint8_t { Data, TagOpen, Tag, Bang, Comment, Raw, RawEnd, Entity };

  void byte(uint8_t b);
  void cp(uint32_t c);           // one decoded codepoint
  void data(uint32_t c);         // Data state
  void entity_end(uint32_t c, bool has_terminator);
  void tag_done();
  void start_tag(const std::string& name, const std::string& raw);
  void end_tag(const std::string& name);
  void text_cp(uint32_t c);      // decoded visible text (entities already resolved)
  void visible(uint32_t c);      // a character that is shown
  void write_cp(uint32_t c);
  void put(char c);
  void flush();
  void brk(int n);
  void open_link(const std::string& href);
  void close_link();
  void literal(const char* s);
  static std::string attr(const std::string& raw, const char* name);
  bool skipping() const { return !skip_name_.empty(); }

  std::string base_;
  Sink sink_;
  void* ctx_;
  size_t max_input_, seen_ = 0;
  bool truncated_ = false, failed_ = false;

  // byte decoder
  bool latin1_ = false;
  uint8_t pend_[4];
  uint8_t npend_ = 0, need_ = 0;
  uint32_t acc_ = 0;

  // tokenizer
  St st_ = St::Data;
  bool started_ = false, plain_ = false;
  std::string tag_;
  char quote_ = 0;
  int bang_ = 0;       // chars of "--" matched after "<!"
  int dashes_ = 0;     // comment end detection
  bool bogus_ = false; // <!DOCTYPE> or <?pi>: ends at the first '>'
  std::string raw_name_;
  size_t raw_pos_ = 0;
  char ent_[16];
  uint8_t ent_n_ = 0;
  std::string skip_name_;
  int skip_depth_ = 0;
  bool in_title_ = false, title_done_ = false;
  int pre_ = 0;

  // output
  char obuf_[256];
  size_t olen_ = 0;
  bool have_out_ = false, line_start_ = true, space_pending_ = false;
  int nl_pending_ = 0;
  uint32_t visible_count_ = 0;

  std::string title_;
  std::vector<std::string> links_;
  int cur_link_ = 0;            // 1-based number of the open anchor, 0 = none
  bool cur_link_new_ = false;
  uint32_t link_visible_at_ = 0;
};

}  // namespace text
