#!/usr/bin/env bash
# Shipwright device-safety gate (plan section 4: S1, S2, S4 literal rules; platformio upload lock).
#   scripts/safety_gate.sh              scan the repo, exit 1 on any violation
#   scripts/safety_gate.sh --self-test  plant one violation per rule in a temp tree, expect failure
# Env: SHIPWRIGHT_ROOT overrides the tree to scan (used by --self-test).
# Portable: bash 3.2, BSD grep/awk (no grep -P, no \s or \b).
set -u
SELF="$0"
case "$SELF" in /*) ;; *) SELF="$(pwd)/$SELF" ;; esac
HERE="$(cd "$(dirname "$SELF")" && pwd)"
ROOT="${SHIPWRIGHT_ROOT:-$(dirname "$HERE")}"
SELF_NAME="safety_gate.sh"

# ---- patterns (ERE, BSD-safe; "\b" written as a non-word-char-or-end group) ----
S1_PAT='burn[-_ ]?(efuse|key|bit|block|custom)|write[-_]protect[-_]efuse|read[-_]protect[-_]efuse|esp_efuse_write|esp_efuse_batch_write|esp_efuse_set_|esp_flash_encryption_|esp_secure_boot|CONFIG_SECURE_|CONFIG_FLASH_ENCRYPTION|esp_efuse_disable_rom_download_mode|esp_efuse_enable_rom_secure_download_mode|esp_efuse_update_secure_version|esp_flash_encrypt_|EFUSE_PGM_|EFUSE_CMD_REG|efuse_hal_|efuse_ll_'
S2_WRITE_PAT='write[-_]flash'
S2_FORBID_PAT='erase[-_]flash|erase[-_]region|merge[-_]bin|bootloader\.bin|partitions\.bin'
S2_FW_PAT='esp_partition_write|esp_partition_erase_range|esp_flash_write|esp_flash_erase|esp_ota_|spi_flash_write|spi_flash_erase|esp_rom_spiflash_|bootloader_flash_|ESP\.flashWrite|flashEraseSector|partitionWrite|partitionEraseRange|(^|[^0-9A-Za-z_])Update\.[A-Za-z]|HTTPUpdate|esp_https_ota|nvs_flash_erase|esp_core_dump_image_erase'
# S2 tools: RAM-loader / raw flash-protocol commands that bypass tools/safe_write.py
S2_TOOL_PAT='write[-_]mem|load[-_]ram|flash_begin|flash_defl_begin|espsecure'
S2_UPLOAD_PAT='-t[[:space:]]+upload'
S2_ERASE_PAT='(-t|--target)[[:space:]=]+(erase|erase_upload)([^0-9A-Za-z_]|$)'
WB='([^0-9A-Za-z_]|$)'
S4_PAT="GPIO_NUM_19|GPIO_NUM_20|USB_INT_PHY0|usb_serial_jtag_ll_|RTC_CNTL_USB_CONF|USB\.begin|tud_|tinyusb|USBMSC|UsbMassStorage|deinit_usb_hal|pinMode\(\s*(19|20)\b|digitalWrite\(\s*(19|20)\b|gpio_[a-z_]+\(\s*(19|20)\b|USB_SERIAL_JTAG_[A-Z0-9_]*_REG|PERIPH_USB_DEVICE|\(gpio_num_t\)\s*(19|20)\b|gpio_num_t>\(\s*(19|20)\b"
# GPIO0 (strapping/download-mode pin) must never be a deep-sleep wake source: ext0 on GPIO0, ext1 / gpio-wakeup masks with bit 0
S4_WAKE_PAT='esp_sleep_enable_ext0_wakeup[[:space:]]*\([[:space:]]*(GPIO_NUM_0|0|\(gpio_num_t\)0|static_cast<gpio_num_t>\(0\))[[:space:],)]|(esp_sleep_enable_ext1_wakeup(_io)?|esp_deep_sleep_enable_gpio_wakeup)[[:space:]]*\([^;]*(GPIO_NUM_0([^0-9]|$)|<<[[:space:]]*0([^0-9A-Za-z_]|$)|BIT(64)?\([[:space:]]*0[[:space:]]*\))|esp_sleep_enable_ext1_wakeup(_io)?[[:space:]]*\(([^;]*[^0-9A-Za-z_x])?(0x0*[13579bdf]ULL|1ULL)[[:space:]]*[,)]|esp_deep_sleep_enable_gpio_wakeup[[:space:]]*\(([^;]*[^0-9A-Za-z_x])?(0x0*[13579bdf]|1)[[:space:]]*[,)]'
S4_PAT="$(printf '%s' "$S4_PAT" | sed -e "s/\\\\s/[[:space:]]/g" -e "s/\\\\b/(\\[^0-9A-Za-z_\\]|\$)/g")"

FAILS=0
fail() { echo "FAIL [$1] $2"; FAILS=$((FAILS + 1)); }

# existing scan roots (relative to ROOT); firmware/vendor is excluded from firmware
scan_roots() {
  local r out=""
  for r in firmware tools scripts drydock harbor platformio.ini; do
    [ -e "$ROOT/$r" ] && out="$out $r"
  done
  echo "$out"
}

# gscan <flags> <pattern> <paths...> : grep, excluding build dirs, vendor, and this script
gscan() {
  local flags="$1" pat="$2"; shift 2
  [ $# -gt 0 ] || return 0
  (cd "$ROOT" && grep -rEnI $flags \
     --exclude-dir=.pio --exclude-dir=.venv --exclude-dir=node_modules --exclude-dir=__pycache__ \
     --exclude-dir=vendor --exclude-dir=.git --exclude="$SELF_NAME" \
     -e "$pat" "$@" 2>/dev/null)
}

# rule <id> <desc> <flags> <pattern> [allowed-file-substring] <paths...>  (allowed passed via ALLOW env)
rule_scan() {
  local id="$1" desc="$2" flags="$3" pat="$4"; shift 4
  local hits
  hits="$(gscan "$flags" "$pat" "$@")"
  if [ -n "${ALLOW:-}" ] && [ -n "$hits" ]; then
    hits="$(printf '%s\n' "$hits" | grep -v "^${ALLOW}:" || true)"
  fi
  if [ -n "${ALLOW_LINE:-}" ] && [ -n "$hits" ]; then
    hits="$(printf '%s\n' "$hits" | grep -Ev "$ALLOW_LINE" || true)"
  fi
  if [ -n "$hits" ]; then
    printf '%s\n' "$hits" | while IFS= read -r l; do echo "FAIL [$id] $desc: $l"; done
    FAILS=$((FAILS + $(printf '%s\n' "$hits" | wc -l)))
  fi
}

# fenced code blocks of docs/*.md and README.md, as "file:line:text"
doc_blocks() {
  local f
  for f in "$ROOT"/docs/*.md "$ROOT"/README.md; do
    [ -f "$f" ] || continue
    awk -v F="${f#$ROOT/}" '/^```/ {inb = !inb; next} inb {print F ":" NR ":" $0}' "$f"
  done
}

run_gate() {
  local roots; roots="$(scan_roots)"
  # shellcheck disable=SC2086
  set -- $roots

  # S1: eFuses and security features never touched
  ALLOW="" rule_scan S1 "efuse/security pattern" -i "$S1_PAT" "$@"
  # espefuse may appear only as "espefuse ... summary" inside tools/preflight.py
  local ef
  ef="$(gscan -i 'espefuse' "$@" | grep -v '^tools/preflight\.py:' || true)"
  if [ -n "$ef" ]; then
    printf '%s\n' "$ef" | while IFS= read -r l; do echo "FAIL [S1] espefuse outside tools/preflight.py: $l"; done
    FAILS=$((FAILS + $(printf '%s\n' "$ef" | wc -l)))
  fi
  if [ -f "$ROOT/tools/preflight.py" ]; then
    ef="$(grep -nEi 'espefuse' "$ROOT/tools/preflight.py" | grep -viE 'espefuse.*summary' || true)"
    if [ -n "$ef" ]; then
      printf '%s\n' "$ef" | while IFS= read -r l; do echo "FAIL [S1] espefuse without 'summary' in tools/preflight.py: $l"; done
      FAILS=$((FAILS + $(printf '%s\n' "$ef" | wc -l)))
    fi
  fi
  # vendor: reported, not failed
  if [ -d "$ROOT/firmware/vendor" ]; then
    local vh
    vh="$(cd "$ROOT" && grep -rEnIi -e "$S1_PAT" firmware/vendor 2>/dev/null | grep -v '/\.git/' || true)"
    if [ -n "$vh" ]; then
      echo "note [S1] $(printf '%s\n' "$vh" | wc -l | tr -d ' ') S1-pattern hit(s) in firmware/vendor (reported, not failed):"
      printf '%s\n' "$vh" | head -20 | sed 's/^/    /'
    fi
  fi

  # S2: one write path; no erase/merge/bootloader/partition-table writes
  ALLOW="tools/safe_write\.py" rule_scan S2 "write-flash outside tools/safe_write.py" "" "$S2_WRITE_PAT" "$@"
  local p
  for p in tools scripts; do
    [ -e "$ROOT/$p" ] && ALLOW="" rule_scan S2 "forbidden flash/erase/merge token" "" "$S2_FORBID_PAT" "$p"
  done
  local db
  db="$(doc_blocks | grep -E "$S2_FORBID_PAT|$S2_WRITE_PAT" || true)"
  if [ -n "$db" ]; then
    printf '%s\n' "$db" | while IFS= read -r l; do echo "FAIL [S2] forbidden token in docs command block: $l"; done
    FAILS=$((FAILS + $(printf '%s\n' "$db" | wc -l)))
  fi
  if [ -d "$ROOT/firmware/src" ]; then
    # crash_esp32.cpp mentions the core-dump erase call in a comment only, to document that it is never called.
    ALLOW="firmware/src/hal/esp32/ota_esp32\.cpp" rule_scan S2 "flash/partition/ota API outside ota_esp32.cpp" "" "$S2_FW_PAT" firmware/src
  fi
  # upload lock
  local ini="$ROOT/firmware/platformio.ini" sect
  if [ ! -f "$ini" ]; then
    fail S2 "firmware/platformio.ini missing"
  else
    sect="$(awk '/^\[/ {s = ($0 == "[env:x4c]")} s' "$ini")"
    printf '%s\n' "$sect" | grep -Eq '^upload_protocol[[:space:]]*=[[:space:]]*custom[[:space:]]*$' \
      || fail S2 "env:x4c lacks 'upload_protocol = custom'"
    printf '%s\n' "$sect" | grep -E '^upload_command[[:space:]]*=' | grep -q 'upload disabled: use tools/shipwright_flash.py' \
      || fail S2 "env:x4c upload_command does not print 'upload disabled: use tools/shipwright_flash.py'"
    printf '%s\n' "$sect" | grep -E '^upload_command[[:space:]]*=' | grep -Eq 'exit 1' \
      || fail S2 "env:x4c upload_command does not exit 1"
  fi
  # erase lock: post: extra_script replacing ERASECMD
  if [ -f "$ini" ]; then
    printf '%s\n' "$sect" | grep -Eq '^extra_scripts[[:space:]]*=[[:space:]]*post:scripts/lock_flash\.py[[:space:]]*$' \
      || fail S2 "env:x4c lacks 'extra_scripts = post:scripts/lock_flash.py'"
    if [ ! -f "$ROOT/firmware/scripts/lock_flash.py" ]; then
      fail S2 "firmware/scripts/lock_flash.py missing"
    else
      grep -q 'ERASECMD' "$ROOT/firmware/scripts/lock_flash.py" \
        && grep -q 'erase disabled: use tools/shipwright_flash.py' "$ROOT/firmware/scripts/lock_flash.py" \
        && grep -Eq 'exit 1' "$ROOT/firmware/scripts/lock_flash.py" \
        || fail S2 "firmware/scripts/lock_flash.py does not replace ERASECMD with the refusing stub"
    fi
  fi
  local er
  er="$( { gscan "" "$S2_ERASE_PAT" scripts tools firmware/scripts drydock; doc_blocks | grep -E -e "$S2_ERASE_PAT"; } 2>/dev/null | sort -u)"
  if [ -n "$er" ]; then
    printf '%s\n' "$er" | while IFS= read -r l; do echo "FAIL [S2] erase target found: $l"; done
    FAILS=$((FAILS + $(printf '%s\n' "$er" | wc -l)))
  fi
  local tp
  tp="$( { gscan "" "$S2_TOOL_PAT" tools scripts firmware/scripts drydock; doc_blocks | grep -E -e "$S2_TOOL_PAT"; } 2>/dev/null | sort -u)"
  if [ -n "$tp" ]; then
    printf '%s\n' "$tp" | while IFS= read -r l; do echo "FAIL [S2] RAM-loader/raw flash command found: $l"; done
    FAILS=$((FAILS + $(printf '%s\n' "$tp" | wc -l)))
  fi
  local up
  up="$( { gscan "" "$S2_UPLOAD_PAT" scripts tools firmware/scripts drydock; doc_blocks | grep -E -e "$S2_UPLOAD_PAT"; } 2>/dev/null | sort -u)"
  if [ -n "$up" ]; then
    printf '%s\n' "$up" | while IFS= read -r l; do echo "FAIL [S2] '-t upload' found: $l"; done
    FAILS=$((FAILS + $(printf '%s\n' "$up" | wc -l)))
  fi

  # S4: USB recoverability (GPIO19/20, USB PHY) outside usb_esp32.cpp
  # The one allowed non-usb_esp32.cpp mention: the lib_deps link line for the SDK's UsbMassStorage library
  # (a build dependency; it touches no pins until usb_esp32.cpp calls it).
  ALLOW="firmware/src/hal/esp32/usb_esp32\.cpp" ALLOW_LINE='^firmware/platformio\.ini:[0-9]+:[[:space:]]*UsbMassStorage=symlink://vendor/freeink-sdk/libs/hardware/UsbMassStorage[[:space:]]*$' \
    rule_scan S4 "USB/GPIO19-20 token outside usb_esp32.cpp" "" "$S4_PAT" "$@"

  # S4: GPIO0 is never a deep-sleep wake source (anywhere in the firmware sources)
  if [ -d "$ROOT/firmware/src" ]; then
    ALLOW="" rule_scan S4 "GPIO0 as deep-sleep wake source" "" "$S4_WAKE_PAT" firmware/src
  fi
  # S4: the x4c env keeps the default USB-Serial/JTAG console (-DARDUINO_USB_MODE=1)
  if [ -f "$ini" ]; then
    printf '%s\n' "$sect" | grep -Eq '^[[:space:]]*-DARDUINO_USB_MODE=1[[:space:]]*$' \
      || fail S4 "env:x4c lacks '-DARDUINO_USB_MODE=1'"
  fi

  # TLS: certificates are always validated (5A); no insecure-TLS switches in firmware sources
  if [ -d "$ROOT/firmware/src" ]; then
    ALLOW="" rule_scan TLS "insecure TLS option (certificates must be validated)" "" 'setInsecure|CERT_NONE|MBEDTLS_SSL_VERIFY_NONE|VERIFY_NONE' firmware/src
  fi

  if [ "$FAILS" -ne 0 ]; then
    echo "safety_gate: FAILED ($FAILS violation(s))"
    return 1
  fi
  echo "safety_gate: ok"
  return 0
}

# ------------------------------------------------------------------ self-test
make_base() {
  local d="$1"
  mkdir -p "$d/firmware/src/hal/esp32" "$d/firmware/vendor/sdk" "$d/tools" "$d/scripts" "$d/docs" "$d/drydock" "$d/harbor"
  cat > "$d/firmware/platformio.ini" <<'INI'
[env:x4c]
upload_protocol = custom
build_flags =
  -DARDUINO_USB_MODE=1
upload_command = sh -c 'echo "upload disabled: use tools/shipwright_flash.py"; exit 1'
extra_scripts = post:scripts/lock_flash.py
[env:native]
platform = native
INI
  mkdir -p "$d/firmware/scripts"
  printf 'env.Replace(ERASECMD=%s)\n' "'sh -c \"echo erase disabled: use tools/shipwright_flash.py; exit 1\"'" > "$d/firmware/scripts/lock_flash.py"
  echo '// ok' > "$d/firmware/src/main.cpp"
  echo '// esp_ota_get_next_update_partition esp_partition_write' > "$d/firmware/src/hal/esp32/ota_esp32.cpp"
  echo '// tud_ GPIO_NUM_19 USBMSC' > "$d/firmware/src/hal/esp32/usb_esp32.cpp"
  echo '# write-flash lives here' > "$d/tools/safe_write.py"
  echo 'run(["espefuse", "summary"])' > "$d/tools/preflight.py"
  echo '# ok' > "$d/scripts/x.sh"
  printf '# doc\n```\nscripts/check.sh all\n```\n' > "$d/docs/a.md"
  printf 'lib_deps =\n  UsbMassStorage=symlink://vendor/freeink-sdk/libs/hardware/UsbMassStorage\n' >> "$d/firmware/platformio.ini"
  echo 'burn_efuse in vendor is only reported' > "$d/firmware/vendor/sdk/v.c"
}

ST_FAILS=0
# st_case <name> <expect:fail|pass> <relpath> <content> [mode: append|doc|sed-ini]
st_case() {
  local name="$1" expect="$2" rel="$3" content="$4" t rc
  t="$(mktemp -d "${TMPDIR:-/tmp}/swgate.XXXXXX")"
  make_base "$t"
  mkdir -p "$(dirname "$t/$rel")"
  printf '%s\n' "$content" >> "$t/$rel"
  SHIPWRIGHT_ROOT="$t" bash "$SELF" >/dev/null 2>&1; rc=$?
  rm -rf "$t"
  if [ "$expect" = fail ] && [ "$rc" -eq 0 ]; then echo "  self-test MISS (gate passed): $name"; ST_FAILS=$((ST_FAILS + 1))
  elif [ "$expect" = pass ] && [ "$rc" -ne 0 ]; then echo "  self-test BAD (gate failed): $name"; ST_FAILS=$((ST_FAILS + 1))
  else echo "  ok: $name ($expect)"; fi
}

self_test() {
  local t rc
  echo "safety_gate self-test (temp trees under ${TMPDIR:-/tmp})"
  st_case "baseline clean tree" pass scripts/x.sh '# nothing'
  # S1: every pattern family
  local s1
  for s1 in 'burn_efuse' 'burn-key x' 'burn bit' 'burn_block' 'burn-custom' 'write_protect_efuse' 'read-protect-efuse' \
            'esp_efuse_write_field' 'esp_efuse_batch_write()' 'esp_efuse_set_rom_log' 'esp_flash_encryption_enabled' \
            'esp_secure_boot_enabled' 'CONFIG_SECURE_BOOT=y' 'CONFIG_FLASH_ENCRYPTION_ENABLED'; do
    st_case "S1 firmware: $s1" fail firmware/src/foo.cpp "// $s1"
  done
  st_case "S1 tools" fail tools/t.py "# burn_efuse"
  st_case "S1 scripts" fail scripts/y.sh "# CONFIG_SECURE_BOOT"
  st_case "S1 drydock" fail drydock/d.py "# esp_secure_boot"
  st_case "S1 harbor" fail harbor/h.ts "// burn_key"
  st_case "S1 platformio.ini" fail firmware/platformio.ini "build_flags = -DCONFIG_SECURE_BOOT"
  st_case "S1 espefuse outside preflight" fail tools/other.py 'run(["espefuse", "summary"])'
  st_case "S1 espefuse without summary in preflight" fail tools/preflight.py 'run(["espefuse", "dump"])'
  st_case "S1 vendor hit is reported not failed" pass firmware/vendor/sdk/v.c 'esp_efuse_write_field'
  # S2
  st_case "S2 write-flash in tools" fail tools/other.py 'run(["write-flash"])'
  st_case "S2 write_flash in scripts" fail scripts/y.sh 'esptool write_flash 0x0 x'
  st_case "S2 write-flash in firmware" fail firmware/src/foo.cpp '// write-flash'
  st_case "S2 erase-flash" fail tools/other.py 'erase-flash'
  st_case "S2 erase_region" fail scripts/y.sh 'esptool erase_region'
  st_case "S2 merge-bin" fail tools/other.py 'merge-bin'
  st_case "S2 bootloader.bin" fail scripts/y.sh 'cp bootloader.bin x'
  st_case "S2 partitions.bin" fail tools/other.py 'partitions.bin'
  st_case "S2 forbidden token in docs command block" fail docs/b.md "$(printf '```\nesptool erase-flash\n```')"
  st_case "S2 write-flash in docs command block" fail docs/b.md "$(printf '```\nesptool write-flash 0x10000 firmware.bin\n```')"
  st_case "S2 write-flash in docs prose is allowed" pass docs/b.md 'prose may mention write-flash as the single path'
  st_case "S2 -t upload in firmware/scripts" fail firmware/scripts/x.py 'pio run -t upload'
  st_case "S2 -t upload in drydock" fail drydock/bin/drydock 'pio run -t upload'
  st_case "S2 forbidden token in docs prose is allowed" pass docs/b.md 'prose may mention erase-flash as forbidden'
  for s1 in esp_partition_write esp_partition_erase_range esp_flash_write esp_flash_erase esp_ota_begin; do
    st_case "S2 firmware: $s1 outside ota_esp32.cpp" fail firmware/src/foo.cpp "// $s1"
  done
  st_case "S2 -t upload in script" fail scripts/y.sh 'pio run -t upload'
  st_case "S2 -t upload in doc command block" fail docs/b.md "$(printf '```\npio run -t   upload\n```')"
  st_case "S2 -t upload in doc prose is allowed" pass docs/b.md 'prose says never use -t upload'
  # S2 upload lock removal
  t="$(mktemp -d "${TMPDIR:-/tmp}/swgate.XXXXXX")"; make_base "$t"
  grep -v '^upload_protocol' "$t/firmware/platformio.ini" > "$t/p" && mv "$t/p" "$t/firmware/platformio.ini"
  SHIPWRIGHT_ROOT="$t" bash "$SELF" >/dev/null 2>&1; rc=$?; rm -rf "$t"
  if [ "$rc" -eq 0 ]; then echo "  self-test MISS: missing upload_protocol"; ST_FAILS=$((ST_FAILS + 1)); else echo "  ok: S2 missing upload_protocol (fail)"; fi
  t="$(mktemp -d "${TMPDIR:-/tmp}/swgate.XXXXXX")"; make_base "$t"
  grep -v '^upload_command' "$t/firmware/platformio.ini" > "$t/p" && mv "$t/p" "$t/firmware/platformio.ini"
  SHIPWRIGHT_ROOT="$t" bash "$SELF" >/dev/null 2>&1; rc=$?; rm -rf "$t"
  if [ "$rc" -eq 0 ]; then echo "  self-test MISS: missing upload_command"; ST_FAILS=$((ST_FAILS + 1)); else echo "  ok: S2 missing upload_command (fail)"; fi
  t="$(mktemp -d "${TMPDIR:-/tmp}/swgate.XXXXXX")"; make_base "$t"
  sed -e 's/exit 1/exit 0/' "$t/firmware/platformio.ini" > "$t/p" && mv "$t/p" "$t/firmware/platformio.ini"
  SHIPWRIGHT_ROOT="$t" bash "$SELF" >/dev/null 2>&1; rc=$?; rm -rf "$t"
  if [ "$rc" -eq 0 ]; then echo "  self-test MISS: upload_command exits 0"; ST_FAILS=$((ST_FAILS + 1)); else echo "  ok: S2 upload_command exits 0 (fail)"; fi
  st_case "S2 -t erase in script" fail scripts/y.sh 'pio run -e x4c -t erase'
  st_case "S2 -t erase_upload in script" fail tools/t.sh 'pio run -t erase_upload'
  st_case "S2 -t erase in doc command block" fail docs/b.md "$(printf '```\npio run -t erase\n```')"
  st_case "S2 -t erase in doc prose is allowed" pass docs/b.md 'prose says never use -t erase'
  t="$(mktemp -d "${TMPDIR:-/tmp}/swgate.XXXXXX")"; make_base "$t"
  rm "$t/firmware/scripts/lock_flash.py"
  SHIPWRIGHT_ROOT="$t" bash "$SELF" >/dev/null 2>&1; rc=$?; rm -rf "$t"
  if [ "$rc" -eq 0 ]; then echo "  self-test MISS: missing lock_flash.py"; ST_FAILS=$((ST_FAILS + 1)); else echo "  ok: S2 missing lock_flash.py (fail)"; fi
  t="$(mktemp -d "${TMPDIR:-/tmp}/swgate.XXXXXX")"; make_base "$t"
  grep -v '^extra_scripts' "$t/firmware/platformio.ini" > "$t/p" && mv "$t/p" "$t/firmware/platformio.ini"
  SHIPWRIGHT_ROOT="$t" bash "$SELF" >/dev/null 2>&1; rc=$?; rm -rf "$t"
  if [ "$rc" -eq 0 ]; then echo "  self-test MISS: missing extra_scripts"; ST_FAILS=$((ST_FAILS + 1)); else echo "  ok: S2 missing extra_scripts (fail)"; fi
  t="$(mktemp -d "${TMPDIR:-/tmp}/swgate.XXXXXX")"; make_base "$t"
  echo '# nothing' > "$t/firmware/scripts/lock_flash.py"
  SHIPWRIGHT_ROOT="$t" bash "$SELF" >/dev/null 2>&1; rc=$?; rm -rf "$t"
  if [ "$rc" -eq 0 ]; then echo "  self-test MISS: neutered lock_flash.py"; ST_FAILS=$((ST_FAILS + 1)); else echo "  ok: S2 neutered lock_flash.py (fail)"; fi
  for s1 in 'esp_efuse_disable_rom_download_mode()' 'esp_efuse_enable_rom_secure_download_mode()' 'esp_efuse_update_secure_version(1)' \
            'esp_flash_encrypt_state()' 'esp_flash_encrypt_check_and_update' 'REG_WRITE(EFUSE_PGM_DATA0_REG, 1)' 'x = EFUSE_CMD_REG;' \
            'efuse_hal_program(0)' 'efuse_ll_set_pgm_cmd(1)'; do
    st_case "S1 firmware: $s1" fail firmware/src/foo.cpp "// $s1"
  done
  # S2 additions
  for s1 in 'spi_flash_write(0, p, n)' 'spi_flash_erase_range(0, 4096)' 'esp_rom_spiflash_write(0, p, n)' 'bootloader_flash_write(0, p, n, 0)' \
            'ESP.flashWrite(0, p, n)' 'flashEraseSector(1)' 'partitionWrite(p)' 'partitionEraseRange(p)' 'Update.begin(100)' \
            'HTTPUpdate u;' 'esp_https_ota(&cfg)' 'nvs_flash_erase()' 'esp_core_dump_image_erase()'; do
    st_case "S2 firmware: $s1 outside ota_esp32.cpp" fail firmware/src/foo.cpp "// $s1"
  done
  st_case "S2 Update. prose after a word is allowed" pass firmware/src/foo.cpp '// the Boot Update. Done'
  for s1 in 'esptool write-mem 0x40000000 x' 'esptool write_mem 0 1' 'esptool load-ram stub.bin' 'esptool load_ram stub.bin' \
            'flash_begin(1,2,3,4)' 'flash_defl_begin(1,2,3,4)' 'espsecure.py sign_data'; do
    st_case "S2 tools: $s1" fail tools/other.py "# $s1"
  done
  st_case "S2 tools token in scripts" fail scripts/y.sh 'esptool load-ram x'
  st_case "S2 tools token in docs command block" fail docs/b.md "$(printf '```\nesptool write-mem 0 1\n```')"
  st_case "S2 tools token in docs prose is allowed" pass docs/b.md 'prose may mention load-ram as forbidden'
  # S4 additions
  for s1 in 'REG_READ(USB_SERIAL_JTAG_CONF0_REG)' 'REG_GET_FIELD(USB_SERIAL_JTAG_FRAM_NUM_REG, X)' 'periph_module_enable(PERIPH_USB_DEVICE_MODULE)' \
            'gpio_set_direction((gpio_num_t)19, GPIO_MODE_INPUT)' 'x = (gpio_num_t) 20;' 'gpio_reset_pin(static_cast<gpio_num_t>(19))'; do
    st_case "S4 firmware: $s1" fail firmware/src/foo.cpp "x; $s1"
  done
  st_case "S4 gpio_num_t variable cast is allowed" pass firmware/src/foo.cpp 'gpio_wakeup_enable(static_cast<gpio_num_t>(pin), x);'
  st_case "S4 gpio_num_t 190 is not pin 19" pass firmware/src/foo.cpp 'x = (gpio_num_t)190;'
  st_case "S4 new register/PHY tokens allowed in usb_esp32.cpp" pass firmware/src/hal/esp32/usb_esp32.cpp 'USB_SERIAL_JTAG_FRAM_NUM_REG PERIPH_USB_DEVICE (gpio_num_t)19'
  for s1 in 'esp_sleep_enable_ext0_wakeup(GPIO_NUM_0, 0);' 'esp_sleep_enable_ext0_wakeup(0, 0);' 'esp_sleep_enable_ext0_wakeup((gpio_num_t)0, 1);' \
            'esp_sleep_enable_ext1_wakeup(1ULL << 0, m);' 'esp_sleep_enable_ext1_wakeup(BIT64(0), m);' 'esp_sleep_enable_ext1_wakeup(1ULL, m);' \
            'esp_sleep_enable_ext1_wakeup((1ULL << 3) | (1ULL << GPIO_NUM_0), m);' 'esp_sleep_enable_ext1_wakeup_io(1ULL<<0, m);' \
            'esp_deep_sleep_enable_gpio_wakeup(BIT(0), m);' 'esp_deep_sleep_enable_gpio_wakeup(1, m);' 'esp_deep_sleep_enable_gpio_wakeup(1 << 0, m);'; do
    st_case "S4 GPIO0 deep-sleep wake: $s1" fail firmware/src/foo.cpp "$s1"
  done
  st_case "S4 ext0 on another pin is allowed" pass firmware/src/foo.cpp 'esp_sleep_enable_ext0_wakeup(GPIO_NUM_3, 0);'
  st_case "S4 ext0 on pin 03 is allowed" pass firmware/src/foo.cpp 'esp_sleep_enable_ext0_wakeup((gpio_num_t)3, 0);'
  st_case "S4 ext1 on bit 3 is allowed" pass firmware/src/foo.cpp 'esp_sleep_enable_ext1_wakeup(1ULL << 3, m);'
  t="$(mktemp -d "${TMPDIR:-/tmp}/swgate.XXXXXX")"; make_base "$t"
  grep -v 'ARDUINO_USB_MODE' "$t/firmware/platformio.ini" > "$t/p" && mv "$t/p" "$t/firmware/platformio.ini"
  SHIPWRIGHT_ROOT="$t" bash "$SELF" >/dev/null 2>&1; rc=$?; rm -rf "$t"
  if [ "$rc" -eq 0 ]; then echo "  self-test MISS: missing ARDUINO_USB_MODE=1"; ST_FAILS=$((ST_FAILS + 1)); else echo "  ok: S4 missing -DARDUINO_USB_MODE=1 (fail)"; fi
  t="$(mktemp -d "${TMPDIR:-/tmp}/swgate.XXXXXX")"; make_base "$t"
  sed -e 's/ARDUINO_USB_MODE=1/ARDUINO_USB_MODE=0/' "$t/firmware/platformio.ini" > "$t/p" && mv "$t/p" "$t/firmware/platformio.ini"
  SHIPWRIGHT_ROOT="$t" bash "$SELF" >/dev/null 2>&1; rc=$?; rm -rf "$t"
  if [ "$rc" -eq 0 ]; then echo "  self-test MISS: ARDUINO_USB_MODE=0"; ST_FAILS=$((ST_FAILS + 1)); else echo "  ok: S4 -DARDUINO_USB_MODE=0 (fail)"; fi
  # S4
  for s1 in 'GPIO_NUM_19' 'GPIO_NUM_20' 'USB_INT_PHY0' 'usb_serial_jtag_ll_set_phy()' 'RTC_CNTL_USB_CONF' 'USB.begin()' 'tud_task()' \
            'tinyusb' 'USBMSC msc' 'UsbMassStorage' 'deinit_usb_hal()' 'pinMode(19, OUTPUT)' 'pinMode( 20, INPUT)' \
            'digitalWrite(19, HIGH)' 'digitalWrite(20,LOW)' 'gpio_set_level(19, 1)' 'gpio_config_x( 20 )'; do
    st_case "S4 firmware: $s1" fail firmware/src/foo.cpp "x; $s1"
  done
  st_case "S4 UsbMassStorage as build flag in platformio.ini" fail firmware/platformio.ini 'build_flags = -DUsbMassStorage'
  st_case "S4 in tools" fail tools/t.py "# GPIO_NUM_20"
  st_case "TLS setInsecure" fail firmware/src/foo.cpp 'client.setInsecure();'
  st_case "TLS MBEDTLS_SSL_VERIFY_NONE" fail firmware/src/foo.cpp 'x = MBEDTLS_SSL_VERIFY_NONE;'
  st_case "S4 pinMode(190) is not pin 19" pass firmware/src/foo.cpp 'pinMode(190, OUTPUT);'
  st_case "S4 allowed in usb_esp32.cpp" pass firmware/src/hal/esp32/usb_esp32.cpp 'tinyusb GPIO_NUM_19 pinMode(19, OUTPUT)'
  st_case "S2 ota API allowed in ota_esp32.cpp" pass firmware/src/hal/esp32/ota_esp32.cpp 'esp_ota_set_boot_partition esp_flash_erase'
  if [ "$ST_FAILS" -ne 0 ]; then echo "safety_gate self-test: FAILED ($ST_FAILS)"; return 1; fi
  echo "safety_gate self-test: ok"
  return 0
}

case "${1:-}" in
  --self-test) self_test; exit $? ;;
  "") run_gate; exit $? ;;
  *) echo "usage: $0 [--self-test]"; exit 2 ;;
esac
