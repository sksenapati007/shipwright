#include "vendor_link.h"

// <climits> first: on the xtensa toolchain <limits.h> alone does not define LLONG_MAX in C++ TUs, and
// stock luaconf.h (which we do not edit) then refuses to build.
#include <climits>

extern "C" {
#include "lauxlib.h"
#include "lua.h"
#include "qrcodegen.h"
#include "sha256.h"
}

#include <FreeInkBook.h>
#include <FreeInkUIDisplayTarget.h>
#include <TtfFont.h>
#include <layout/ChapterLayout.h>

#include "gfx/fonts/NotoSans20Font.h"

// ponytail: link-proof only; Phase 3 replaces this with the real scripting/ui/reader modules.
VendorLinkInfo vendor_link_probe() {
  VendorLinkInfo v{};
  v.lua_version = LUA_RELEASE;
  SHA256_CTX ctx;
  BYTE out[SHA256_BLOCK_SIZE];
  sha256_init(&ctx);
  sha256_update(&ctx, (const BYTE*)"abc", 3);
  sha256_final(&ctx, out);
  v.sha256_abc_0 = out[0];
  static uint8_t temp[qrcodegen_BUFFER_LEN_FOR_VERSION(1)];
  static uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(1)];
  if (qrcodegen_encodeText("hi", temp, qr, qrcodegen_Ecc_LOW, 1, 1, qrcodegen_Mask_AUTO, true))
    v.qr_hi_size = qrcodegen_getSize(qr);
  v.font_ui_lineh = freeink::ui::kNotoSans20Font.yAdvance;

  // Take addresses so the linker keeps FreeInkBook, FreeInkFont and FreeInkUI code, plus Lua's core.
  static const void* volatile refs[5];
  static auto bookOpen = &freeink::book::Book::open;
  static auto ttfInit = &freeink::font::TtfFont::init;
  static auto* volatile keep1 = &bookOpen;
  static auto* volatile keep2 = &ttfInit;
  refs[0] = reinterpret_cast<const void*>(&luaL_newstate);
  refs[1] = reinterpret_cast<const void*>(&freeink::book::ChapterLayout::layout);
  refs[2] = keep1;
  refs[3] = keep2;
  static uint8_t nofb;
  freeink::ui::DisplayTarget t(&nofb, 8, 8, 1, freeink::ui::Orientation::LandscapeCounterClockwise);
  refs[4] = &t;
  int n = 0;
  for (auto& r : refs) n += r != nullptr;
  v.sdk_refs = n;
  return v;
}
