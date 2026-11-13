// Version and board marker. The marker string is embedded in the image so the installer's
// board-identity check (S3) can find it: "SHIPWRIGHT-BOARD-V1:x4c;".
#pragma once

#define SHIPWRIGHT_VERSION "0.0.1"
#define SHIPWRIGHT_API_LEVEL 1
#define SHIPWRIGHT_BOARD_ID "x4c"
#define SHIPWRIGHT_BOARD_TAG "SHIPWRIGHT-BOARD-V1:" SHIPWRIGHT_BOARD_ID ";"

namespace version {
// main.cpp references this so the linker keeps it in the image.
inline constexpr char BOARD_TAG[] = SHIPWRIGHT_BOARD_TAG;
inline constexpr char VERSION[] = SHIPWRIGHT_VERSION;
}  // namespace version
