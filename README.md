# Shipwright OS

Custom firmware and installer for the ESP32-S3 Xteink X4 Classic e-reader.

## Setup (macOS, Apple Silicon)

Requires Python 3.12 (`brew install python@3.12`). Do not use the default
`python3` if it is newer; PlatformIO needs 3.12.

```bash
/opt/homebrew/bin/python3.12 -m venv .venv
source .venv/bin/activate
pip install -r requirements-dev.txt     # platformio, esptool, pyserial, pytest, jsonschema, pillow
pio --version
python -m esptool version
```

Installer-only users need just `pip install -r tools/requirements.txt`.

The first `pio pkg install -d firmware -e x4c` downloads the platform and
toolchain (over 1 GB). The cache lives in `~/.platformio`.

Clone with submodules: `git clone --recurse-submodules ...`
(or `git submodule update --init`).

Phase 0 is host-only. Anything touching the device is in `docs/ON-DEVICE-CHECKLIST.md`.

## More docs

Publishing Harbor and the Dock catalogue: [docs/PUBLISH.md](docs/PUBLISH.md). Step-by-step guides: [docs/guides/](docs/guides/).
