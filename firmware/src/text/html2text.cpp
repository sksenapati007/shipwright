#include "text/html2text.h"

#include <stdio.h>
#include <string.h>

#include "net/http_util.h"
#include "text/entities.h"

namespace text {

namespace {

char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }
bool is_ws(uint32_t c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }
bool is_alnum(uint32_t c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }


bool one_of(const std::string& n, const char* const* list) {
  for (; *list; list++)
    if (n == *list) return true;
  return false;
}

const char* const kSkip[] = {"nav", "noscript", "svg", "template", "iframe", "select", nullptr};
const char* const kBlock2[] = {"p", "h1", "h2", "h3", "h4", "h5", "h6", "ul", "ol", "table", "blockquote", "pre",
                               "section", "article", "header", "footer", "main", "dl", "form", "figure", "fieldset",
                               "address", "details", "summary", nullptr};
const char* const kBlock1[] = {"div", "tr", "dt", "dd", "caption", "figcaption", "aside", "center", nullptr};

}  // namespace

Html2Text::Html2Text(const char* base, Sink sink, void* ctx, size_t max_input)
    : base_(base ? base : ""), sink_(sink), ctx_(ctx), max_input_(max_input) {}

// ---------------------------------------------------------------------------------------------- output

void Html2Text::flush() {
  if (olen_ && sink_ && !failed_) {
    if (!sink_(ctx_, obuf_, olen_)) failed_ = true;
  }
  olen_ = 0;
}

void Html2Text::put(char c) {
  if (olen_ == sizeof obuf_) flush();
  obuf_[olen_++] = c;
}

void Html2Text::write_cp(uint32_t c) {
  char b[4];
  const size_t n = utf8_encode(c, b);
  for (size_t i = 0; i < n; i++) put(b[i]);
}

// ponytail: every break is a blank line. ChapterLayout::layoutPlainText (the pager) joins single newlines into one
// paragraph, so list items, table rows and <br> lines would run together; upgrade path: a line-preserving mode in the
// plain-text layout, then restore single newlines here.
void Html2Text::brk(int) {
  if (!have_out_) return;
  nl_pending_ = 2;
  space_pending_ = false;
}

// A shown character: pending line breaks first, else a collapsed space between words.
void Html2Text::visible(uint32_t c) {
  if (nl_pending_ > 0) {
    for (int i = 0; i < nl_pending_; i++) put('\n');
    line_start_ = true;
  } else if (space_pending_ && !line_start_) {
    put(' ');
  }
  nl_pending_ = 0;
  space_pending_ = false;
  write_cp(c);
  have_out_ = true;
  line_start_ = c == '\n';
  visible_count_++;
}

void Html2Text::literal(const char* s) {
  for (; *s; s++) text_cp((uint8_t)*s);
}

void Html2Text::text_cp(uint32_t c) {
  if (skipping()) return;
  if (in_title_) {
    if (is_ws(c)) {
      if (!title_.empty() && title_.back() != ' ') title_ += ' ';
    } else if (title_.size() < TITLE_MAX) {
      char b[4];
      const size_t n = utf8_encode(c, b);
      if (title_.size() + n <= TITLE_MAX) title_.append(b, n);
    }
    return;
  }
  if (c == 0xA0) {  // nbsp: a space that does not collapse
    visible(' ');
    return;
  }
  if (c == 0xFEFF || c == 0x200B || c == 0xAD || c == 0x200C || c == 0x200D) return;
  if (pre_ > 0 || plain_) {
    if (c == '\n') {
      if (have_out_) nl_pending_ = 2;  // each pre line is its own paragraph (see brk)
      return;
    }
    if (c == '\r') return;
    if (c == '\t') {
      for (int i = 0; i < 4; i++) visible(' ');
      return;
    }
    if (c < 0x20) return;
    visible(c);
    return;
  }
  if (is_ws(c)) {
    if (nl_pending_ == 0) space_pending_ = true;
    return;
  }
  if (c < 0x20 || (c >= 0x7F && c < 0xA0)) return;
  visible(c);
}

// ---------------------------------------------------------------------------------------------- links

void Html2Text::open_link(const std::string& href) {
  if (cur_link_) close_link();
  if (skipping() || in_title_) return;
  std::string h = href;
  decode_entities(h);
  size_t a = 0;
  while (a < h.size() && is_ws((uint8_t)h[a])) a++;
  h.erase(0, a);
  while (!h.empty() && is_ws((uint8_t)h.back())) h.pop_back();
  if (h.empty() || h[0] == '#') return;
  char abs[net::kMaxUrl];
  if (!net::resolve_url(base_.c_str(), h.c_str(), abs, sizeof abs)) return;
  for (size_t i = 0; i < links_.size(); i++)
    if (links_[i] == abs) {
      cur_link_ = (int)i + 1;
      cur_link_new_ = false;
      link_visible_at_ = visible_count_;
      return;
    }
  if ((int)links_.size() >= MAX_LINKS) return;
  links_.push_back(abs);
  cur_link_ = (int)links_.size();
  cur_link_new_ = true;
  link_visible_at_ = visible_count_;
}

void Html2Text::close_link() {
  if (!cur_link_) return;
  if (visible_count_ != link_visible_at_) {
    char m[16];
    snprintf(m, sizeof m, "[%d]", cur_link_);
    if (nl_pending_ == 0) space_pending_ = true;
    for (const char* p = m; *p; p++) visible((uint8_t)*p);
  } else if (cur_link_new_ && cur_link_ == (int)links_.size()) {
    links_.pop_back();  // an anchor with no text (an image link) is not a link the reader can pick
  }
  cur_link_ = 0;
}

std::string Html2Text::links_text() const {
  std::string s;
  for (const std::string& l : links_) {
    s += l;
    s += '\n';
  }
  return s;
}

// ---------------------------------------------------------------------------------------------- tags

// Value of attribute `name` in the raw tag text (name already skipped past); "" when absent.
std::string Html2Text::attr(const std::string& raw, const char* name) {
  const size_t nl = strlen(name);
  size_t i = 0;
  while (i < raw.size() && !is_ws((uint8_t)raw[i]) && raw[i] != '/') i++;  // tag name
  while (i < raw.size()) {
    while (i < raw.size() && (is_ws((uint8_t)raw[i]) || raw[i] == '/')) i++;
    size_t s = i;
    while (i < raw.size() && !is_ws((uint8_t)raw[i]) && raw[i] != '=' && raw[i] != '/') i++;
    const std::string key = raw.substr(s, i - s);
    while (i < raw.size() && is_ws((uint8_t)raw[i])) i++;
    std::string val;
    if (i < raw.size() && raw[i] == '=') {
      i++;
      while (i < raw.size() && is_ws((uint8_t)raw[i])) i++;
      if (i < raw.size() && (raw[i] == '"' || raw[i] == '\'')) {
        const char q = raw[i++];
        s = i;
        while (i < raw.size() && raw[i] != q) i++;
        val = raw.substr(s, i - s);
        if (i < raw.size()) i++;
      } else {
        s = i;
        while (i < raw.size() && !is_ws((uint8_t)raw[i])) i++;
        val = raw.substr(s, i - s);
      }
    }
    if (key.size() == nl) {
      bool eq = true;
      for (size_t k = 0; k < nl; k++)
        if (lower(key[k]) != name[k]) eq = false;
      if (eq) return val;
    }
  }
  return "";
}

void Html2Text::start_tag(const std::string& name, const std::string& raw) {
  const bool self_close = !raw.empty() && raw.back() == '/';
  if (name == "script" || name == "style") {
    if (!self_close) {
      st_ = St::Raw;
      raw_name_ = name;
      raw_pos_ = 0;
    }
    return;
  }
  if (skipping()) {
    if (name == skip_name_ && !self_close) skip_depth_++;
    return;
  }
  if (one_of(name, kSkip)) {
    if (!self_close) {
      close_link();
      skip_name_ = name;
      skip_depth_ = 1;
    }
    return;
  }
  if (name == "title") {
    if (!title_done_) in_title_ = true;
    return;
  }
  if (name == "meta") {
    std::string cs = attr(raw, "charset");
    if (cs.empty()) {
      const std::string content = attr(raw, "content");
      std::string low;
      for (char c : content) low += lower(c);
      const size_t k = low.find("charset=");
      if (k != std::string::npos) {
        size_t e = k + 8;
        while (e < low.size() && low[e] != ';' && low[e] != ' ' && low[e] != '"') e++;
        cs = low.substr(k + 8, e - k - 8);
      }
    }
    std::string low;
    for (char c : cs) low += lower(c);
    if (low == "iso-8859-1" || low == "latin1" || low == "latin-1" || low == "windows-1252" || low == "cp1252" ||
        low == "iso8859-1")
      latin1_ = true;
    else if (low == "utf-8" || low == "utf8")
      latin1_ = false;
    return;
  }
  if (name == "a") {
    open_link(attr(raw, "href"));
    return;
  }
  if (name == "br") {
    if (have_out_) {
      nl_pending_ = 2;
      space_pending_ = false;
    }
    return;
  }
  if (name == "hr") {
    brk(1);
    literal("--------");
    brk(1);
    return;
  }
  if (name == "li") {
    brk(1);
    visible('-');
    visible(' ');
    space_pending_ = false;
    return;
  }
  if (name == "td" || name == "th") {
    if (nl_pending_ == 0) space_pending_ = true;
    return;
  }
  if (name == "pre") {
    brk(2);
    pre_++;
    return;
  }
  if (one_of(name, kBlock2)) brk(2);
  else if (one_of(name, kBlock1)) brk(1);
}

void Html2Text::end_tag(const std::string& name) {
  if (skipping()) {
    if (name == skip_name_ && --skip_depth_ <= 0) {
      skip_name_.clear();
      skip_depth_ = 0;
    }
    return;
  }
  if (name == "title") {
    if (in_title_) {
      in_title_ = false;
      title_done_ = true;
      while (!title_.empty() && title_.back() == ' ') title_.pop_back();
    }
    return;
  }
  if (name == "a") {
    close_link();
    return;
  }
  if (name == "pre") {
    if (pre_ > 0) pre_--;
    brk(2);
    return;
  }
  if (one_of(name, kBlock2)) brk(2);
  else if (one_of(name, kBlock1)) brk(1);
}

void Html2Text::tag_done() {
  std::string name;
  size_t i = 0;
  const bool end = !tag_.empty() && tag_[0] == '/';
  if (end) i = 1;
  while (i < tag_.size() && !is_ws((uint8_t)tag_[i]) && tag_[i] != '/') name += lower(tag_[i++]);
  std::string raw = end ? tag_.substr(1) : tag_;
  while (!raw.empty() && is_ws((uint8_t)raw.back())) raw.pop_back();
  if (name.empty()) return;
  if (end) end_tag(name);
  else start_tag(name, raw);
}

// ---------------------------------------------------------------------------------------------- tokenizer

void Html2Text::entity_end(uint32_t c, bool has_terminator) {
  // ent_ holds the characters after '&'. Known references decode; anything else stays literal.
  const uint32_t v = ent_n_ ? entity_codepoint(ent_, ent_n_) : 0;
  st_ = St::Data;
  if (v) {
    text_cp(v);
    if (!has_terminator) data(c);
    return;
  }
  text_cp('&');
  for (uint8_t i = 0; i < ent_n_; i++) text_cp((uint8_t)ent_[i]);
  if (has_terminator) text_cp(';');
  else data(c);
}

void Html2Text::data(uint32_t c) {
  if (plain_) {
    text_cp(c);
    return;
  }
  if (c == '<') {
    st_ = St::TagOpen;
    tag_.clear();
    return;
  }
  if (c == '&') {
    st_ = St::Entity;
    ent_n_ = 0;
    return;
  }
  text_cp(c);
}

void Html2Text::cp(uint32_t c) {
  if (!started_) {
    if (is_ws(c) || c == 0xFEFF) return;
    started_ = true;
    plain_ = c != '<';
  }
  switch (st_) {
    case St::Data: data(c); return;
    case St::TagOpen:
      if ((c < 128 && is_alnum(c)) || c == '/') {
        st_ = St::Tag;
        quote_ = 0;
        tag_ += (char)c;
      } else if (c == '!') {
        st_ = St::Bang;
        bang_ = 0;
      } else if (c == '?') {
        st_ = St::Comment;  // processing instruction: dropped up to '>'
        bogus_ = true;
      } else {
        st_ = St::Data;
        text_cp('<');
        data(c);
      }
      return;
    case St::Tag:
      if (quote_) {
        if (c == (uint32_t)quote_) quote_ = 0;
      } else if (c == '"' || c == '\'') {
        quote_ = (char)c;
      } else if (c == '>') {
        st_ = St::Data;
        tag_done();
        return;
      }
      if (tag_.size() < 2048) {
        char b[4];
        const size_t n = utf8_encode(c, b);
        tag_.append(b, n);
      }
      return;
    case St::Bang:
      if (c == '-' && bang_ < 2) {
        if (++bang_ == 2) {
          st_ = St::Comment;
          bogus_ = false;
          dashes_ = 0;
        }
      } else if (c == '>') {
        st_ = St::Data;
      } else if (bang_ < 2) {
        st_ = St::Comment;  // <!DOCTYPE ...>: dropped up to '>'
        bogus_ = true;
      }
      return;
    case St::Comment:
      if (c == '>' && (bogus_ || dashes_ >= 2)) {
        st_ = St::Data;
        return;
      }
      if (c == '-') dashes_++;
      else dashes_ = 0;
      return;
    case St::Raw:
      // Looking for "</name" followed by whitespace, '/' or '>'.
      if (raw_pos_ == 0) {
        if (c == '<') raw_pos_ = 1;
      } else if (raw_pos_ == 1) {
        raw_pos_ = c == '/' ? 2 : (c == '<' ? 1 : 0);
      } else if (raw_pos_ < 2 + raw_name_.size()) {
        if (c < 128 && lower((char)c) == raw_name_[raw_pos_ - 2]) raw_pos_++;
        else raw_pos_ = c == '<' ? 1 : 0;
      } else {
        if (c == '>') {
          st_ = St::Data;
        } else if (is_ws(c) || c == '/') {
          st_ = St::RawEnd;
        } else {
          raw_pos_ = c == '<' ? 1 : 0;
        }
      }
      return;
    case St::RawEnd:
      if (c == '>') st_ = St::Data;
      return;
    case St::Entity:
      if (c < 128 && (is_alnum(c) || (c == '#' && ent_n_ == 0))) {
        if (ent_n_ < sizeof ent_ - 1) {
          ent_[ent_n_++] = (char)c;
          return;
        }
        entity_end(c, false);  // too long to be a reference
        return;
      }
      if (c == ';') {
        entity_end(c, true);
        return;
      }
      entity_end(c, false);
      return;
  }
}

// ---------------------------------------------------------------------------------------------- bytes

void Html2Text::byte(uint8_t b) {
  if (latin1_) {
    while (npend_) cp(cp1252_to_unicode(pend_[--npend_]));  // (only after a charset switch mid-sequence)
    need_ = 0;
    cp(b < 0x80 ? b : cp1252_to_unicode(b));
    return;
  }
  for (;;) {
    if (need_ == 0) {
      if (b < 0x80) {
        cp(b);
      } else if (b >= 0xC2 && b <= 0xF4) {
        pend_[0] = b;
        npend_ = 1;
        need_ = b >= 0xF0 ? 3 : b >= 0xE0 ? 2 : 1;
        acc_ = b >= 0xF0 ? (b & 0x07u) : b >= 0xE0 ? (b & 0x0Fu) : (b & 0x1Fu);
      } else {
        cp(cp1252_to_unicode(b));  // not valid UTF-8 anywhere: Latin-1 / Windows-1252
      }
      return;
    }
    if ((b & 0xC0) == 0x80) {
      pend_[npend_++] = b;
      acc_ = (acc_ << 6) | (b & 0x3Fu);
      if (--need_ == 0) {
        const uint32_t min = npend_ == 2 ? 0x80 : npend_ == 3 ? 0x800 : 0x10000;
        const uint32_t v = acc_;
        const uint8_t n = npend_;
        npend_ = 0;
        if (v < min || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) {
          // overlong or surrogate: the bytes were Latin-1 after all
          for (uint8_t i = 0; i < n; i++) cp(cp1252_to_unicode(pend_[i]));
        } else {
          cp(v);
        }
      }
      return;
    }
    // A lead byte not followed by continuations: it and what followed it were Latin-1; b starts over.
    const uint8_t n = npend_;
    uint8_t keep[4];
    memcpy(keep, pend_, n);
    npend_ = 0;
    need_ = 0;
    for (uint8_t i = 0; i < n; i++) cp(cp1252_to_unicode(keep[i]));
  }
}

bool Html2Text::feed(const uint8_t* p, size_t n) {
  for (size_t i = 0; i < n; i++) {
    if (failed_) return false;
    if (seen_ >= max_input_) {
      truncated_ = true;
      return false;
    }
    seen_++;
    byte(p[i]);
  }
  return !failed_;
}

void Html2Text::finish() {
  // A byte sequence cut short by the end of input was Latin-1.
  while (npend_) {
    const uint8_t n = npend_;
    uint8_t keep[4];
    memcpy(keep, pend_, n);
    npend_ = 0;
    need_ = 0;
    for (uint8_t i = 0; i < n; i++) cp(cp1252_to_unicode(keep[i]));
  }
  if (st_ == St::Entity) {
    entity_end(' ', false);  // "&amp" at the very end still decodes
    space_pending_ = false;
  }
  // An unfinished tag, comment or script is dropped.
  st_ = St::Data;
  in_title_ = false;
  close_link();
  if (have_out_) put('\n');
  flush();
}

}  // namespace text
