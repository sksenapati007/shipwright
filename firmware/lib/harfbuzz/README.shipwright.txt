HarfBuzz 11.2.1 (MIT, see COPYING), used only to shape Devanagari syllables for book text (src/text/deva_font.cpp).
Source: https://github.com/harfbuzz/harfbuzz/releases/download/11.2.1/harfbuzz-11.2.1.tar.xz
        sha256 093714c8548a285094685f0bdc999e202d666b59eeb3df2ff921ab68b8336a49
Kept unmodified from that tarball: src/hb*.hh, src/hb*.h, src/OT/ and the src/*.cc listed in src/hb_tu.cc. Dropped: the
subsetter, cairo/CoreText/DirectWrite/GDI/GLib/GObject/ICU/FreeType/Graphite/Uniscribe/WASM back ends, tests, utilities,
the Rust and Python generators. hb_tu.cc is our single translation unit (the file list of upstream harfbuzz.cc minus those
back ends); library.json holds the build flags (HB_TINY = HB_LEAN + HB_MINI + size-optimised, no threads; HB_CUSTOM_MALLOC
routes every allocation through hb_*_impl in src/text/deva_font.cpp, which uses PSRAM).
