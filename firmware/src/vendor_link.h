#pragma once
// Phase 0 (task 0.5): proves the vendored libs and the three freestanding SDK libraries link into
// both the device image and the host binaries. Portable code (no device headers).
#include <stdint.h>

struct VendorLinkInfo {
  const char* lua_version;  // "Lua 5.4.9"
  uint8_t sha256_abc_0;     // first byte of sha256("abc"), 0xba
  int qr_hi_size;           // qrcodegen "hi" => 21
  int font_ui_lineh;        // generated NotoSans20 yAdvance
  int sdk_refs;             // count of SDK entry points referenced (keeps them linked)
};

VendorLinkInfo vendor_link_probe();
