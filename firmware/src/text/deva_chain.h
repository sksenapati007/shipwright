// The reader's font chain with Devanagari folding in front of the SDK's ligature rule (see text/deva.h). Everything else
// is the SDK FontChain: the Latin faces keep their glyph, kerning and fallback behaviour byte for byte.
#pragma once
#include <TtfFont.h>

#include "text/deva.h"

namespace deva {

class Chain : public freeink::font::FontChain {
 public:
  // True once the Devanagari faces are in the chain; until then fold() is never offered, so a missing font cannot turn
  // text into atoms nobody can draw.
  void set_enabled(bool on) { enabled_ = on; }
  bool enabled() const { return enabled_; }

  uint32_t ligature(uint32_t left, uint32_t right, uint8_t styleFlags) override {
    if (enabled_ && deva::is_fold_candidate(left)) {
      const uint32_t atom = deva::fold(left, right);
      if (atom != 0) return atom;
    }
    return freeink::font::FontChain::ligature(left, right, styleFlags);
  }

 private:
  bool enabled_ = false;
};

}  // namespace deva
