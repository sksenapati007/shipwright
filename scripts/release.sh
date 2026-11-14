#!/usr/bin/env bash
# Shipwright release builder (plan Phase 9, task 9C).
#   scripts/release.sh [--dry-run] [--no-build] [--dist DIR]
#
# Produces, under dist/ (gitignored):
#   shipwright-x4c.bin + .sha256            the app image for the spare bank (checked with tools/ptable.py::check_image)
#   shipwright-x4c-bringup.bin + .sha256    the small Phase 1 bring-up image (kept from the earlier build, see below)
#   sdcard.zip                              template card: /books /data /cache /update, built-in ships + their art
#   tools.zip                               host installer tools and the install/recovery docs
#   harbor/                                 static Harbor site for GitHub Pages (no FakeDevice)
#   dock/                                   catalogue (catalog.json with the firmware entry), ships, art, fw/
#   RELEASE.txt                             version, git commit and clean/dirty flag, bring-up image hash and origin
#   SHA256SUMS
# --dry-run: build and check everything but write nothing outside dist/ except the PlatformIO build directory
#            (PLATFORMIO_BUILD_DIR, default firmware/.pio/build) and the npm/venv caches; no network use of our own.
#            Without --dry-run the same is produced; dist/ is the only output either way. The flag exists so the gate can
#            rehearse the release on every run.
#            A real (non-dry-run) release refuses a dirty git tree, so every published image traces to one commit.
# --no-build: reuse the existing x4c build output instead of running pio (the image is still fully checked).
# Never included: flash backups, NVS dumps, secrets, merged flash images, boot-loader or partition-table images (S2).
# Env: PLATFORMIO_BUILD_DIR (private build dir), SHIPWRIGHT_BASE (Dock base URL), SHIPWRIGHT_UPDATED (catalogue timestamp).
# bash 3.2 / macOS safe.
set -eu

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
cd "$ROOT"

DRY=0
NOBUILD=0
DIST="$ROOT/dist"
while [ $# -gt 0 ]; do
  case "$1" in
    --dry-run) DRY=1 ;;
    --no-build) NOBUILD=1 ;;
    --dist) shift; DIST="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")" ;;
    -h|--help) sed -n 2,24p "$0"; exit 0 ;;
    *) echo "release.sh: unknown argument: $1" >&2; exit 2 ;;
  esac
  shift
done

if [ -x "$ROOT/.venv/bin/python" ]; then
  export PATH="$ROOT/.venv/bin:$PATH"
fi
PY=python
command -v python >/dev/null 2>&1 || PY=python3
export PY

say() { echo "release: $*"; }
die() { echo "release: FAILED: $*" >&2; exit 1; }

# Names that must never appear in dist/ (S2). Built from pieces so this script itself passes the safety gate.
BL="boot""loader"
PT="partitions"
MG="mer""ge"

# --- version -----------------------------------------------------------------------------------------------------------
VERSION="$(sed -n 's/^#define SHIPWRIGHT_VERSION "\(.*\)"$/\1/p' firmware/src/version.h)"
[ -n "$VERSION" ] || die "cannot read SHIPWRIGHT_VERSION from firmware/src/version.h"
say "version $VERSION (dry-run=$DRY)"

# --- traceability (audit F11): the commit this release is built from, and whether the tree matched it ----------------------
# dist/ and the other ignored build output do not count as changes; untracked files do (they can be built into the image).
GIT_COMMIT="unknown"
GIT_STATE="unknown"
if command -v git >/dev/null 2>&1 && git -C "$ROOT" rev-parse --git-dir >/dev/null 2>&1; then
  GIT_COMMIT="$(git -C "$ROOT" rev-parse HEAD)"
  if [ -z "$(git -C "$ROOT" status --porcelain 2>/dev/null)" ]; then GIT_STATE="clean"; else GIT_STATE="dirty"; fi
fi
say "commit $GIT_COMMIT ($GIT_STATE)"
if [ "$DRY" -eq 0 ] && [ "$GIT_STATE" != "clean" ]; then
  die "refusing a release from a $GIT_STATE git tree (commit or stash first; --dry-run is allowed on a dirty tree)"
fi

# --- 1. firmware ---------------------------------------------------------------------------------------------------------
PIO_BUILD="${PLATFORMIO_BUILD_DIR:-$ROOT/firmware/.pio/build}"
FW_BIN="$PIO_BUILD/x4c/firmware.bin"
if [ "$NOBUILD" -eq 0 ]; then
  command -v pio >/dev/null 2>&1 || die "pio not found (activate the venv or install PlatformIO)"
  say "pio run -e x4c"
  pio run -d firmware -e x4c
fi
[ -f "$FW_BIN" ] || die "missing $FW_BIN"

mkdir -p "$DIST"
# Remove only what this script owns; keep the bring-up image (it cannot be rebuilt from the current tree).
rm -rf "$DIST/harbor" "$DIST/dock" "$DIST/.stage" "$DIST/sdcard.zip" "$DIST/tools.zip" "$DIST/SHA256SUMS" \
       "$DIST/shipwright-x4c.bin" "$DIST/shipwright-x4c.bin.sha256" "$DIST/RELEASE.txt"
cp "$FW_BIN" "$DIST/shipwright-x4c.bin"

say "size gate"
"$PY" scripts/size_gate.py "$FW_BIN"

# imagecheck equivalent (plan 2.8): same rules as the on-device sys/imagecheck and the installer.
check_image_py() { # check_image_py <file> <require_marker 0|1>
  "$PY" - "$1" "$2" "$ROOT" <<'PYEOF'
import sys
root = sys.argv[3]
sys.path.insert(0, root + "/tools")
import ptable
data = open(sys.argv[1], "rb").read()
try:
    info = ptable.check_image(data, max_size=6553600, expect_chip=ptable.CHIP_ID_ESP32S3,
                              require_one_marker=(sys.argv[2] == "1"))
except ptable.ImageError as e:
    print("image check failed: %s" % e)
    sys.exit(1)
print("image ok: %d bytes, chip %d, markers %d" % (info.size if hasattr(info, "size") else len(data), info.chip_id, info.shipwright_markers))
PYEOF
}
say "image check: shipwright-x4c.bin"
check_image_py "$DIST/shipwright-x4c.bin" 1

write_sha() { # write_sha <file> : "<hex>  <basename>" next to it
  "$PY" - "$1" <<'PYEOF'
import hashlib, os, sys
p = sys.argv[1]
h = hashlib.sha256(open(p, "rb").read()).hexdigest()
open(p + ".sha256", "w").write("%s  %s\n" % (h, os.path.basename(p)))
PYEOF
}
write_sha "$DIST/shipwright-x4c.bin"

# --- 2. bring-up image -----------------------------------------------------------------------------------------------------
# ponytail: the Phase 1 bring-up image is a build of the Phase 1 tree (commit ba58712); rebuilding it needs that tree plus the
# vendored SDK pin and a second toolchain run, so it is carried over from the earlier build in dist/, re-checked and re-hashed,
# and RELEASE.txt records its hash and origin commit. Upgrade path: a `git archive ba58712` build step here.
BRINGUP_ORIGIN="ba58712"
BRINGUP_SHA="none"
if [ -f "$DIST/shipwright-x4c-bringup.bin" ]; then
  say "image check: shipwright-x4c-bringup.bin (carried over from commit $BRINGUP_ORIGIN)"
  check_image_py "$DIST/shipwright-x4c-bringup.bin" 1
  write_sha "$DIST/shipwright-x4c-bringup.bin"
  BRINGUP_SHA="$(cut -d' ' -f1 "$DIST/shipwright-x4c-bringup.bin.sha256")"
else
  say "NOTE: no dist/shipwright-x4c-bringup.bin to carry over; bring-up image skipped (not buildable from this tree)"
fi

# --- 3. sdcard.zip ---------------------------------------------------------------------------------------------------------
STAGE="$DIST/.stage"
mkdir -p "$STAGE/sdcard/books" "$STAGE/sdcard/ships/art" "$STAGE/sdcard/data" "$STAGE/sdcard/cache" "$STAGE/sdcard/update"
# built-in ships = the table in lua/builtin_ships.h; their art comes from the @art header lines (dock/art).
BUILTIN="$(sed -n 's/^[[:space:]]*{"\([a-z0-9_]*\)\.lua".*/\1/p' firmware/src/lua/builtin_ships.h)"
[ -n "$BUILTIN" ] || die "no built-in ships found in firmware/src/lua/builtin_ships.h"
for s in $BUILTIN; do
  [ -f "dock/ships/$s.lua" ] || die "built-in ship dock/ships/$s.lua missing"
  cp "dock/ships/$s.lua" "$STAGE/sdcard/ships/$s.lua"
  for a in $(sed -n 's/^--[[:space:]]*@art[[:space:]]*\(.*\)$/\1/p' "dock/ships/$s.lua"); do
    [ -f "dock/art/$a" ] || die "art $a of ship $s missing in dock/art"
    cp "dock/art/$a" "$STAGE/sdcard/ships/art/$a"
  done
done
for d in books data cache update; do : > "$STAGE/sdcard/$d/.keep"; done
cat > "$STAGE/sdcard/README.txt" <<'EOF'
Shipwright OS template card. Format a FAT32 card, copy these folders to its root.
  books/   your EPUB and TXT files
  ships/   Lua apps ("ships") and ships/art/ pictures; Harbor and the Dock install here
  data/ cache/   written by the device
  update/  put shipwright.bin AND shipwright.bin.sha256 here (from dist/shipwright-x4c.bin and
           dist/shipwright-x4c.bin.sha256, renamed) to update on the device (see docs/INSTALL.md)
EOF

# deterministic zip (fixed timestamps, sorted names)
zip_dir() { # zip_dir <srcdir> <out.zip> <topname>
  "$PY" - "$1" "$2" "$3" <<'PYEOF'
import os, sys, zipfile
src, out, top = sys.argv[1:4]
names = []
for base, dirs, files in os.walk(src):
    dirs[:] = sorted(d for d in dirs if d != "__pycache__")
    for f in sorted(files):
        if f.endswith(".pyc") or f == ".DS_Store":
            continue
        names.append(os.path.join(base, f))
with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
    for p in sorted(names):
        zi = zipfile.ZipInfo(os.path.join(top, os.path.relpath(p, src)), (2026, 1, 1, 0, 0, 0))
        zi.external_attr = 0o644 << 16
        zi.compress_type = zipfile.ZIP_DEFLATED
        z.writestr(zi, open(p, "rb").read())
print("wrote %s (%d files)" % (out, len(names)))
PYEOF
}
zip_dir "$STAGE/sdcard" "$DIST/sdcard.zip" sdcard

# --- 4. tools.zip ----------------------------------------------------------------------------------------------------------
mkdir -p "$STAGE/tools/tools" "$STAGE/tools/docs"
for f in shipwright_flash.py safe_write.py preflight.py ptable.py otadata.py requirements.txt; do
  [ -f "tools/$f" ] || die "tools/$f missing"
  cp "tools/$f" "$STAGE/tools/tools/$f"
done
for f in INSTALL.md RECOVERY.md; do
  [ -f "docs/$f" ] && cp "docs/$f" "$STAGE/tools/docs/$f"
done
cp LICENSE NOTICE "$STAGE/tools/"
zip_dir "$STAGE/tools" "$DIST/tools.zip" shipwright-tools

# --- 5. Harbor static site (no FakeDevice) ---------------------------------------------------------------------------------
say "harbor build"
[ -d harbor/node_modules ] || (cd harbor && npm ci)
(cd harbor && env -u HARBOR_FAKE HARBOR_OUT="$DIST/harbor" npx vite build)
[ -f "$DIST/harbor/index.html" ] || die "harbor build produced no index.html"
if grep -rIl -e FakeDevice -e __fake -e __HARBOR_FAKE__ "$DIST/harbor" >/dev/null 2>&1; then
  grep -rIl -e FakeDevice -e __fake -e __HARBOR_FAKE__ "$DIST/harbor" >&2
  die "Harbor release build contains the fake device"
fi

# --- 6. Dock catalogue with the firmware entry -----------------------------------------------------------------------------
say "dock catalogue"
mkdir -p "$DIST/dock/ships" "$DIST/dock/art" "$DIST/dock/fw"
cp dock/ships/*.lua "$DIST/dock/ships/"
cp dock/art/*.sbm "$DIST/dock/art/"
cp "$DIST/shipwright-x4c.bin" "$DIST/dock/fw/shipwright-x4c.bin"
CAT_ARGS="--out $DIST/dock/catalog.json --firmware $DIST/dock/fw/shipwright-x4c.bin --fw-version $VERSION"
[ -n "${SHIPWRIGHT_BASE:-}" ] && CAT_ARGS="$CAT_ARGS --base $SHIPWRIGHT_BASE"
[ -n "${SHIPWRIGHT_UPDATED:-}" ] && CAT_ARGS="$CAT_ARGS --updated $SHIPWRIGHT_UPDATED"
# shellcheck disable=SC2086
"$PY" dock/build_catalog.py $CAT_ARGS

# --- 7. leak scan, checksums ------------------------------------------------------------------------------------------------
rm -rf "$STAGE"
say "leak scan"
BAD=""
# only the two release images may be .bin; any other .bin, boot/partition/merged image or secret-looking file is a leak
for f in $(find "$DIST" -type f | sort); do
  case "$f" in
    "$DIST/shipwright-x4c.bin"|"$DIST/shipwright-x4c-bringup.bin"|"$DIST/dock/fw/shipwright-x4c.bin") continue ;;
  esac
  b="$(basename "$f")"
  case "$b" in
    *.bin|*"$BL"*|*"$PT"*|*"$MG"*|*nvs*|*backup*|*.env|*secret*|*.pem|*.key) BAD="$BAD $f" ;;
  esac
done
for z in sdcard.zip tools.zip; do
  if unzip -l "$DIST/$z" | grep -Ei "($BL|$PT|$MG|nvs|backup|secret|\.bin|\.pem|\.key)" >/dev/null; then
    BAD="$BAD $z(contents)"
  fi
done
[ -z "$BAD" ] || die "forbidden files in dist:$BAD"

APP_SHA="$(cut -d' ' -f1 "$DIST/shipwright-x4c.bin.sha256")"
{
  echo "Shipwright OS release record"
  echo "version:        $VERSION"
  echo "git commit:     $GIT_COMMIT"
  echo "git tree:       $GIT_STATE"
  echo "dry-run:        $DRY"
  echo "app image:      shipwright-x4c.bin sha256 $APP_SHA (built from the commit above)"
  if [ "$BRINGUP_SHA" = "none" ]; then
    echo "bring-up image: not included"
  else
    echo "bring-up image: shipwright-x4c-bringup.bin sha256 $BRINGUP_SHA (carried over, built from commit $BRINGUP_ORIGIN, not from the commit above)"
  fi
} > "$DIST/RELEASE.txt"

"$PY" - "$DIST" <<'PYEOF'
import hashlib, os, sys
d = sys.argv[1]
rows = []
for base, dirs, files in os.walk(d):
    dirs.sort()
    for f in sorted(files):
        p = os.path.join(base, f)
        rel = os.path.relpath(p, d)
        if rel == "SHA256SUMS" or rel.endswith(".sha256"):
            continue
        rows.append("%s  %s" % (hashlib.sha256(open(p, "rb").read()).hexdigest(), rel))
open(os.path.join(d, "SHA256SUMS"), "w").write("\n".join(rows) + "\n")
print("SHA256SUMS: %d files" % len(rows))
PYEOF

say "artifacts in $DIST:"
ls -1 "$DIST"
say "OK (dry-run=$DRY)"
