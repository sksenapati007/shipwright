#!/usr/bin/env python3
"""Generate docs/BUILD-FACTS.md from the installed Arduino framework and the built x4c image.

Host-only: reads files under ~/.platformio and runs `esptool image-info` on a .bin (no serial port).
Usage: sdkconfig_facts.py [--image PATH] [--out PATH] [--check] | --self-test
  --check   print the facts to stdout and do not write the file
"""
import glob
import json
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PIO = os.path.expanduser(os.environ.get("PLATFORMIO_CORE_DIR", "~/.platformio"))
DEFAULT_IMAGE = os.path.join(ROOT, "firmware", ".pio", "build", "x4c", "firmware.bin")
DEFAULT_OUT = os.path.join(ROOT, "docs", "BUILD-FACTS.md")
EXPECTED_IDF = "v5.5.5"

# The facts the plan (task 0.4) asks for.
KEYS = [
    "CONFIG_APP_ROLLBACK_ENABLE",
    "CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE",
    "CONFIG_SPIRAM_USE_MALLOC",
    "CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL",
    "CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC",
    "CONFIG_BT_ENABLED",
    "CONFIG_BT_NIMBLE_ENABLED",
    "CONFIG_BT_CONTROLLER_ENABLED",
    "CONFIG_BT_CTRL_MODE_EFF",
    "CONFIG_BT_CTRL_MODE_BLE_ONLY",
    "CONFIG_BT_CTRL_MODE_BTDM",
    "CONFIG_BT_CTRL_MODE_BR_EDR_ONLY",
    "CONFIG_TINYUSB_ENABLED",
    "CONFIG_TINYUSB_MSC_ENABLED",
]


def parse_sdkconfig_h(text):
    """Return {NAME: value-string} for every `#define CONFIG_X value` line."""
    out = {}
    for m in re.finditer(r"^#define\s+(CONFIG_[A-Za-z0-9_]+)(?:[ \t]+(.*))?$", text, re.M):
        out[m.group(1)] = (m.group(2) or "").strip()
    return out


def resolve(cfg, name, depth=0):
    """Value of name, following one-level aliases (#define A B where B is another CONFIG_)."""
    if name not in cfg:
        return None
    v = cfg[name]
    if depth < 4 and v in cfg:
        return resolve(cfg, v, depth + 1) if cfg[v] else "1"
    return v if v != "" else "1"


def ble_mode(cfg):
    if "CONFIG_BT_ENABLED" not in cfg:
        return "bluetooth disabled"
    if "CONFIG_BT_CTRL_MODE_BLE_ONLY" in cfg:
        return "BLE only (CONFIG_BT_CTRL_MODE_BLE_ONLY)"
    if "CONFIG_BT_CTRL_MODE_BTDM" in cfg:
        return "dual mode BR/EDR + BLE"
    if "CONFIG_BT_CTRL_MODE_BR_EDR_ONLY" in cfg:
        return "BR/EDR only"
    eff = cfg.get("CONFIG_BT_CTRL_MODE_EFF")
    if eff == "1":
        # ESP32-S3 controller supports BLE only; the *_EFF value 1 is the BLE-only enum in the IDF controller config
        return "BLE only (CONFIG_BT_CTRL_MODE_EFF=1; the S3 controller has no BR/EDR)"
    return "unknown (CONFIG_BT_CTRL_MODE_EFF=%s)" % eff


def find_framework():
    cands = sorted(glob.glob(os.path.join(PIO, "packages", "framework-arduinoespressif32")))
    libs = sorted(glob.glob(os.path.join(PIO, "packages", "framework-arduinoespressif32-libs")))
    if not cands or not libs:
        raise SystemExit("sdkconfig_facts: framework-arduinoespressif32[-libs] not found under %s/packages" % PIO)
    return cands[0], libs[0]


def framework_version(fw):
    try:
        return json.load(open(os.path.join(fw, "package.json"))).get("version", "?")
    except Exception:
        return "?"


def weak_in_core(fw):
    """Search the core sources for a weak definition of verifyRollbackLater."""
    hits = []
    for path in glob.glob(os.path.join(fw, "cores", "esp32", "*.c")) + glob.glob(os.path.join(fw, "cores", "esp32", "*.cpp")):
        lines = open(path, errors="replace").read().splitlines()
        for i, l in enumerate(lines):
            if "verifyRollbackLater" in l and "weak" in l:
                hits.append("%s:%d: %s" % (os.path.relpath(path, fw), i + 1, l.strip()))
    return hits


def weak_in_elf(elf):
    """Symbol type from the toolchain nm ('W' = weak), or None if unavailable."""
    nms = glob.glob(os.path.join(PIO, "packages", "toolchain-xtensa-esp-elf", "bin", "xtensa-esp32s3-elf-nm"))
    if not nms or not os.path.isfile(elf):
        return None
    try:
        out = subprocess.run([nms[0], "-C", elf], capture_output=True, text=True, timeout=120).stdout
    except Exception:
        return None
    for l in out.splitlines():
        if "verifyRollbackLater" in l:
            return l.strip()
    return "symbol absent from the linked ELF"


def image_info(image):
    if not os.path.isfile(image):
        return None
    r = subprocess.run([sys.executable, "-m", "esptool", "image-info", image],
                       capture_output=True, text=True, timeout=120)
    return r.stdout if r.returncode == 0 else None


def parse_image_info(text):
    f = {}
    for key, pat in (("size", r"Image size:\s*(\d+)"), ("idf", r"ESP-IDF:\s*(\S+)"),
                     ("project", r"Project name:\s*(.+)"), ("chip", r"Detected image type:\s*(.+)"),
                     ("flash_size", r"Flash size:\s*(\S+)"), ("flash_mode", r"Flash mode:\s*(\S+)"),
                     ("app_version", r"App version:\s*(\S+)")):
        m = re.search(pat, text)
        f[key] = m.group(1).strip() if m else None
    return f


def render(cfg, fw_ver, sdk_path, weak_src, weak_elf, info, board_tag_found):
    L = []
    a = L.append
    a("# Build facts")
    a("")
    a("Generated by `scripts/sdkconfig_facts.py`. Do not edit by hand; rerun the script. Host-only: reads the installed")
    a("framework and the built `x4c` image, no device involved.")
    a("")
    a("Sources: Arduino core %s, `%s`; image `firmware/.pio/build/x4c/firmware.bin`." % (fw_ver, sdk_path))
    a("")
    a("## sdkconfig (esp32s3, dio_opi)")
    a("")
    a("| Setting | Value |")
    a("|---|---|")
    for k in KEYS:
        v = resolve(cfg, k)
        a("| `%s` | %s |" % (k, "`%s`" % v if v is not None else "not defined"))
    a("")
    a("BT controller mode: **%s**." % ble_mode(cfg))
    a("")
    rb = resolve(cfg, "CONFIG_APP_ROLLBACK_ENABLE") or resolve(cfg, "CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE")
    mem = resolve(cfg, "CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC")
    a("## Consequences")
    a("")
    if rb:
        a("- Bootloader app rollback is enabled in this core's sdkconfig, so a NEW/pending-verify image can be rolled back by the")
        a("  bootloader. The CrossPoint bootloader already on the device is what actually runs at boot; its behaviour is confirmed on")
        a("  device (Phase 1). Shipwright's app-level path (otadata state NEW, confirm after self-test) is used regardless.")
    else:
        a("- Rollback config is NOT enabled: R6's app-level path (otadata state plus self-test) is the only rollback path. Not a failure.")
    if mem:
        a("- TLS buffers can be placed in PSRAM (`CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC`); the budget's `TLS_INTERNAL` may shrink.")
    else:
        a("- `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC` is not set in the prebuilt core, so TLS allocations follow the malloc policy in the next bullet;")
        a("  `TLS_INTERNAL` in `budget.h` keeps its full 40 KiB until Phase 1 measures it.")
    a("- `CONFIG_SPIRAM_USE_MALLOC=%s`, `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=%s`: `malloc` goes to PSRAM above that size threshold;"
      " smaller blocks stay internal." % (resolve(cfg, "CONFIG_SPIRAM_USE_MALLOC"), resolve(cfg, "CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL")))
    a("- TinyUSB MSC: %s." % ("enabled in the prebuilt core" if resolve(cfg, "CONFIG_TINYUSB_MSC_ENABLED") else "NOT enabled (USB Drive blocked)"))
    a("")
    a("## verifyRollbackLater")
    a("")
    if weak_src:
        a("Weak symbol in the core: **yes**. Shipwright may override it.")
        for h in weak_src:
            a("")
            a("    %s" % h)
    else:
        a("Weak symbol in the core: **no** (no weak definition found in `cores/esp32`).")
    a("")
    a("Linked ELF (toolchain nm; `W` = weak): `%s`." % (weak_elf if weak_elf else "nm unavailable or ELF missing"))
    a("")
    a("## Built image")
    a("")
    if info:
        a("| Field | Value |")
        a("|---|---|")
        a("| Image size (bytes) | %s |" % info["size"])
        a("| Chip | %s |" % info["chip"])
        a("| Flash size / mode | %s / %s |" % (info["flash_size"], info["flash_mode"]))
        a("| Project name | %s |" % info["project"])
        a("| App version | %s |" % info["app_version"])
        a("| ESP-IDF (app descriptor) | %s |" % info["idf"])
        a("")
        if info["idf"] == EXPECTED_IDF:
            a("The app descriptor IDF version matches the expected %s (the same as the CrossPoint image on the device)." % EXPECTED_IDF)
        else:
            a("**Mismatch**: expected IDF %s, image reports %s. Record in the phase review." % (EXPECTED_IDF, info["idf"]))
        a("")
        a("Board marker `SHIPWRIGHT-BOARD-V1:x4c;` present in the image: **%s**." % ("yes" if board_tag_found else "NO"))
    else:
        a("Image not built; run `pio run -d firmware -e x4c` first.")
    a("")
    return "\n".join(L)


def gather(image):
    fw, libs = find_framework()
    sdk = os.path.join(libs, "esp32s3", "dio_opi", "include", "sdkconfig.h")
    if not os.path.isfile(sdk):
        raise SystemExit("sdkconfig_facts: %s not found" % sdk)
    cfg = parse_sdkconfig_h(open(sdk, errors="replace").read())
    txt = image_info(image)
    info = parse_image_info(txt) if txt else None
    tag = False
    if os.path.isfile(image):
        tag = b"SHIPWRIGHT-BOARD-V1:x4c;" in open(image, "rb").read()
    elf = os.path.splitext(image)[0] + ".elf"
    return render(cfg, framework_version(fw), "~/.platformio/packages/framework-arduinoespressif32-libs/esp32s3/dio_opi/include/sdkconfig.h",
                  weak_in_core(fw), weak_in_elf(elf), info, tag)


def self_test():
    sample = "#define CONFIG_A 1\n#define CONFIG_B CONFIG_A\n#define CONFIG_C\n#define CONFIG_S \"x y\"\n// #define CONFIG_NO 1\n"
    c = parse_sdkconfig_h(sample)
    ok = (c.get("CONFIG_A") == "1" and resolve(c, "CONFIG_B") == "1" and resolve(c, "CONFIG_C") == "1"
          and c.get("CONFIG_S") == '"x y"' and "CONFIG_NO" not in c and resolve(c, "CONFIG_MISSING") is None)
    ok = ok and ble_mode({"CONFIG_BT_ENABLED": "1", "CONFIG_BT_CTRL_MODE_EFF": "1"}).startswith("BLE only")
    ok = ok and ble_mode({}) == "bluetooth disabled"
    ii = parse_image_info("Image size: 12 bytes\nESP-IDF: v5.5.5\nFlash size: 16MB\n")
    ok = ok and ii["size"] == "12" and ii["idf"] == "v5.5.5"
    with tempfile.TemporaryDirectory() as d:
        p = os.path.join(d, "x.c")
        open(p, "w").write("bool verifyRollbackLater() __attribute__((weak));\n")
        os.makedirs(os.path.join(d, "cores", "esp32"))
        os.rename(p, os.path.join(d, "cores", "esp32", "x.c"))
        ok = ok and len(weak_in_core(d)) == 1
    out = render(c, "0", "x", [], None, None, False)
    ok = ok and "not defined" in out and "R6" in out
    print("sdkconfig_facts self-test: %s" % ("ok" if ok else "FAILED"))
    return 0 if ok else 1


def keep_static_ram_block(path, text):
    """The static-RAM block is owned by size_gate.py --record-facts; carry it over from the old file."""
    begin, end = "<!-- static-ram:begin", "<!-- static-ram:end -->"
    try:
        old = open(path).read()
    except OSError:
        return text
    i, j = old.find(begin), old.find(end)
    if i < 0 or j < i or begin in text:
        return text
    return text.rstrip("\n") + "\n\n" + old[i:j + len(end)] + "\n"


def main(argv):
    if argv == ["--self-test"]:
        return self_test()
    image, out, check = DEFAULT_IMAGE, DEFAULT_OUT, False
    it = iter(argv)
    for a in it:
        if a == "--image":
            image = next(it)
        elif a == "--out":
            out = next(it)
        elif a == "--check":
            check = True
        else:
            print(__doc__)
            return 2
    text = gather(image)
    if check:
        print(text)
        return 0
    os.makedirs(os.path.dirname(out), exist_ok=True)
    text = keep_static_ram_block(out, text)
    with open(out, "w") as f:
        f.write(text)
    print("sdkconfig_facts: wrote %s" % out)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
