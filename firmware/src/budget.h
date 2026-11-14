// Memory and limit budget: every number from plan 1.6 (RAM budget) and 3.1 (ship.* limits).
// Provisional until the Phase 1 probe. Placement rule: stacks, ISR data, radio controllers stay in
// internal SRAM; everything large and app-owned uses hal::power::psram_alloc().
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace budget {

constexpr size_t KiB = 1024;
constexpr size_t MiB = 1024 * 1024;

// ---- Internal SRAM (plan 1.6) ----
constexpr size_t INTERNAL_HEAP_ASSUMED = 300 * KiB;   // free after core start; corrected by the Phase 1 probe
constexpr size_t APP_TASK_STACK = 32 * KiB;           // SET_LOOP_TASK_STACK_SIZE
constexpr size_t SYSTEM_TASK_STACKS = 24 * KiB;       // prebuilt
constexpr size_t WIFI_STA_INTERNAL = 60 * KiB;
constexpr size_t BLE_INTERNAL = 47 * KiB;
constexpr size_t TLS_INTERNAL = 40 * KiB;             // ~0 with CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC (task 0.4 records)
constexpr size_t USB_MSC_INTERNAL = 20 * KiB;         // USB Drive mode only
constexpr size_t HTTP_SERVER_INTERNAL = 12 * KiB;
constexpr size_t SDMMC_INTERNAL = 8 * KiB;
constexpr size_t WORST_CASE_INTERNAL = 215 * KiB;     // Wi-Fi + BLE + TLS + transfer
constexpr size_t INTERNAL_FREE_FLOOR = 60 * KiB;      // checked before starting a radio

// ---- PSRAM, 8 MB (plan 1.6) ----
constexpr size_t PSRAM_TOTAL = 8 * MiB;
constexpr size_t FB_BYTES = 48000;
constexpr size_t FRAMEBUFFERS = 96 * KiB;             // write + previous frame
constexpr size_t UI_DISPLAY_LIST_ARENA = 40 * KiB;
constexpr size_t LUA_HEAP = 1048576;                  // hard cap, counting lua_Alloc
constexpr size_t FETCH_BODY_PSRAM = 2 * MiB;
constexpr size_t FETCH_JSON_PSRAM = 512 * KiB;
constexpr size_t READER_BOOK_ARENA = 512 * KiB;
constexpr size_t READER_SCRATCH_ARENA = 512 * KiB;
constexpr size_t READER_GLYPH_CACHE = 512 * KiB;
constexpr size_t READER_PAGE_INDEX_ARENA = 64 * KiB;
constexpr int SEARCH_MAX_RESULTS = 100;               // reader/search MAX_RESULTS
constexpr size_t READER_SEARCH_ARENA = 16 * KiB;      // >= SEARCH_MAX_RESULTS * sizeof(Hit) (92 B), transient
constexpr size_t READER_SELECT_BYTES = 27 * KiB;      // reader/select: MAX_WORDS * sizeof(Word) + POOL_BYTES, transient
constexpr size_t DICT_SCREEN_BYTES = 20 * KiB;        // apps/dictionary: 16 KB text + line table, transient
constexpr size_t DICT_TABLE_MAX_BYTES = 64 * KiB;     // sparse index table (TABLE_MAX * 4), transient
constexpr size_t NOTES_TABLE_BYTES = 170 * KiB;       // reader/notes: MAX_NOTES * sizeof(Note) (500 * 336 B), per open book
constexpr size_t FILES_MAX = 300;                     // apps/files: entries listed
constexpr size_t FILES_ARENA = FILES_MAX * 124;       // apps/files: entry records, transient
constexpr size_t LIBRARY_MAX_BOOKS = 2000;          // library scan cap
constexpr size_t STATE_JSON_MAX = 16 * KiB;           // /data/books/<id8>/state.json: reader and library both read at most this
constexpr size_t LIBRARY_ARENA = 384 * KiB;           // book records + path/title string pool, Home > Library only
constexpr size_t BROWSER_HTML_BUFFER = 1 * MiB;
constexpr size_t NIMBLE_HOST_POOLS = 22 * KiB;
constexpr size_t WIFI_LWIP_PSRAM = 150 * KiB;
constexpr size_t TRANSFER_IO_BUFFER = 64 * KiB;       // sync / transfer / update, each
constexpr size_t DOCK_CATALOG_DOC = 1 * MiB;
constexpr size_t JSON_ROW_MAX = 64 * KiB;             // net::jsonfilter: one (picked) row
constexpr size_t DOCK_ASSET_MAX = 256 * KiB;          // Dock: one .sbm asset
constexpr size_t DOCK_INSTALL_FREE_MARGIN = 64 * KiB; // card space kept free after a Dock install
constexpr uint32_t BLE_AUTH_TIMEOUT_MS = 30 * 1000;   // an unauthenticated (unpaired) BLE link is dropped after this long
constexpr uint32_t SYNC_FREE_MARGIN = 4u * 1024 * 1024;  // Harbor sync: card space that must stay free after a PUT
constexpr size_t TRANSFER_CHUNK = 16 * KiB;           // Wi-Fi transfer download chunk (part of TRANSFER_IO_BUFFER)
constexpr size_t READER_TEXT_SCRATCH = 384 * KiB;     // reader/pager.cpp: Gray8 text frame (800x480), thresholded to 1 bpp
constexpr uint32_t TRANSFER_IDLE_STOP_MS = 10 * 60 * 1000;  // Wi-Fi transfer stops its server after this long with no request
constexpr size_t WORST_SIMULTANEOUS_PSRAM = 4 * MiB;  // ship + fetch + BLE + Wi-Fi, reader closed (about 4.0 MB)
constexpr size_t OPENMETEO_MAX_DOC = 64 * KiB;        // net/openmeteo kMaxDoc: forecast / geocoding response and weather.json
constexpr size_t AIRQUALITY_MAX_DOC = 8 * KiB;         // net/airquality kMaxDoc: one air-quality "current" response (stack-free, heap string)
constexpr int CALSTORE_MAX_EVENTS = 2000;             // sys/calstore MAX_EVENTS: 24-byte index entries, 48 KB
constexpr size_t CALSTORE_LINE_CAP = 4096;            // sys/calstore LINE_CAP: longest calendar line kept (buffer is cap + 1)
constexpr size_t CALSTORE_CHUNK = 512;                // sys/calstore CHUNK: card read size
constexpr size_t CALSTORE_BLOCK = 24 * CALSTORE_MAX_EVENTS + CALSTORE_LINE_CAP + 1 + CALSTORE_CHUNK;  // one PSRAM block, ~53 KB
constexpr size_t PSRAM_FREE_FLOOR = 1 * MiB;          // checked before a fetch

// ---- Phase 8 PSRAM users (named in Phase 8.5; each is one transient or per-screen block) ----
constexpr int PAGES_MAX_ENTRIES = 200;                // net/ntfy kMaxPages: the inbox
constexpr size_t PAGES_TABLE_PSRAM = 144 * KiB;       // net/ntfy: PAGES_MAX_ENTRIES * sizeof(Page) (about 131 KB), one block
constexpr size_t PAGES_POLL_MAX = 64 * KiB;           // net/ntfy kMaxPoll: bytes of one poll response read (the rest next poll)
constexpr size_t PAGES_INBOX_FILE_MAX = 768 * KiB;    // net/ntfy: /data/pages/inbox.jsonl read cap
constexpr size_t FEEDS_FEED_READ_MAX = 512 * KiB;     // net/feeds kMaxFeedBytes: bytes read from one feed
constexpr size_t FEEDS_NEWS_DOC_MAX = 96 * KiB;       // net/feeds kMaxNewsDoc: /data/news.json read / write block
constexpr size_t GSNAP_DOC_MAX = 96 * KiB;            // net/gsnap kMaxDoc: gmail.json / drive.json read block
constexpr size_t NOTES_TITLE_TABLE_BYTES = 33000;  // apps/notes: TITLE_CAP (500) * sizeof(TitleEnt) (66 B), per open book
constexpr size_t COMPANION_ITEMS_MAX_BYTES = 16 * KiB;     // apps/companion: kMaxItems (48) * sizeof(Item), on the Companion screen
constexpr size_t LOCK_GITHUB_BODY_MAX = 96 * KiB;     // sys/quietwake: lock-screen GitHub search response (six issues ~ 30 KB)

// ---- ship.* limits, api level 1 (plan 3.1) ----
constexpr size_t LUA_SOURCE_MAX = 131072;
constexpr uint32_t LUA_INSTRUCTIONS_PER_CALLBACK = 2000000;  // count hook; tuned on device in Phase 4
constexpr size_t DL_MAX_ENTRIES = 256;
constexpr size_t DL_MAX_STRING_BYTES = 32 * KiB;
constexpr size_t SAVE_MAX = 16384;
constexpr size_t STASH_MAX_KEYS = 16;
constexpr size_t STASH_VALUE_MAX = 262144;
constexpr size_t STASH_TOTAL_MAX = 2 * MiB;
constexpr size_t FETCH_RESPONSE_MAX = 2 * MiB;
constexpr size_t FETCH_REQUEST_BODY_MAX = 65536;
constexpr size_t LAUNCHER_MAX_SHIPS = 64;
constexpr size_t SHIP_NAME_MAX = 20;
constexpr int SHIP_HEADER_LINES = 10;
constexpr size_t QR_TEXT_MAX = 300;
constexpr int GRID_MAX_DIM = 32;
constexpr int SPACE_PX_MAX = 200;
constexpr uint32_t EVERY_MS_MIN = 250;
constexpr uint32_t EVERY_MS_MAX = 60000;

// ---- Flash / NVS (plan 1.5, 2.7) ----
constexpr size_t APP_BANK_BYTES = 0x640000;           // 6,553,600
constexpr size_t IMAGE_SIZE_GATE = 5767168;           // bank minus 768 KB headroom
constexpr size_t NVS_BYTES = 20 * KiB;                // shared with CrossPoint and stock leftovers
constexpr int NVS_MAX_ACCOUNTS = 6;
constexpr size_t NVS_ACCOUNT_BYTES = 384;
constexpr int NVS_MAX_WIFI_NETWORKS = 6;

static_assert(FRAMEBUFFERS >= 2 * FB_BYTES, "two framebuffers fit the budget");
static_assert(LUA_HEAP == 1048576, "Lua heap hard cap is 1 MiB");
static_assert(IMAGE_SIZE_GATE == APP_BANK_BYTES - 768 * KiB, "size gate is the bank minus 768 KB");
static_assert(WORST_SIMULTANEOUS_PSRAM + PSRAM_FREE_FLOOR <= PSRAM_TOTAL, "PSRAM floor holds in the worst case");
static_assert(WORST_CASE_INTERNAL + INTERNAL_FREE_FLOOR <= INTERNAL_HEAP_ASSUMED,
              "internal worst case plus the floor fits the assumed heap");

}  // namespace budget
