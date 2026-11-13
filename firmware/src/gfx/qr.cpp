// QR drawing on top of nayuki qrcodegen (vendored C library in lib/qrcodegen).
#include <climits>
#include <string.h>

#include "gfx/target.h"
#include "qrcodegen.h"

namespace gfx {

int qr_draw(Target& t, int x, int y, int box, const char* text) {
  if (!text || !*text || strlen(text) > (size_t)QR_MAX_TEXT) return 0;
  // ponytail: two 3918-byte stack buffers (fine on the 32 KB app stack); versions capped at 40 by the library.
  uint8_t temp[qrcodegen_BUFFER_LEN_MAX];
  uint8_t qr[qrcodegen_BUFFER_LEN_MAX];
  if (!qrcodegen_encodeText(text, temp, qr, qrcodegen_Ecc_LOW, qrcodegen_VERSION_MIN, qrcodegen_VERSION_MAX,
                            qrcodegen_Mask_AUTO, true))
    return 0;
  const int n = qrcodegen_getSize(qr);
  const int modules = n + 2 * QR_QUIET;
  const int scale = box / modules;
  if (scale < 1) return 0;
  const int px = modules * scale;
  t.fill(x, y, px, px, Ink::White);
  for (int j = 0; j < n; j++)
    for (int i = 0; i < n; i++)
      if (qrcodegen_getModule(qr, i, j)) t.fill(x + (QR_QUIET + i) * scale, y + (QR_QUIET + j) * scale, scale, scale, Ink::Black);
  return px;
}

}  // namespace gfx
