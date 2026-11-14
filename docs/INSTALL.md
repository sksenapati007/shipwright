# Installing Shipwright OS (Xteink X4 Classic)

Status: v0, written for the Phase 1 bring-up image. Read `RECOVERY.md` first and keep it open.

What the installer does, in one paragraph: it reads the device (read-only preflight), makes a verified full backup, then writes
the Shipwright image into the spare OTA bank only. CrossPoint stays in its own bank. Selecting the new bank is a single
otadata write, so the old firmware is always one `revert` away. The bootloader and partition table are never written.
There is no flag that skips the backup or the preflight.

## Requirements

- macOS, the repo at `/Users/admin/Documents/snailos-rea/shipwright`, Python 3.12 venv at `.venv`.
- USB cable to the X4. The device shows up as `/dev/cu.usbmodem1101` (check with `ls /dev/cu.usbmodem*`, device awake).
- An image built for this board: `dist/shipwright-x4c-bringup.bin`.

## Steps

All commands run from the repo root with the venv active.

```
cd /Users/admin/Documents/snailos-rea/shipwright
source .venv/bin/activate
python -m pip install -r tools/requirements.txt
```

1. Read-only preflight. Checks chip, flash size, PSRAM, eFuses, partition table and board tag. Exit code 1 means refused; nothing was written.

```
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 check
```

If the live firmware carries no board tag the preflight refuses until you add `--i-confirm-board x4c` (only if you are sure the
device is an X4 Classic).

2. Verified backup. Reads the whole 16 MB twice and compares chunk hashes, or verifies an existing backup file against a fresh read
(every region except nvs must match).

```
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 backup
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 backup --verify-existing /Users/admin/Documents/snailos-rea/backup/x4s3-backup-1.bin
```

3. Install. Writes only the spare bank, in 1 MB pieces, each read back and hash-compared, then writes otadata last.

```
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 install dist/shipwright-x4c-bringup.bin
```

If the table has no spare bank (both banks hold a bootable image) the installer refuses unless you pass `--replace-fallback`.

4. Look at the result at any time.

```
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 status
```

5. Go back to the original firmware, or pick a bank by hand (otadata only, after that bank validates).

```
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 revert
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 select app0
```

## What a successful install looks like

- The installer reports the target bank, each 1 MB piece verified, and a new otadata entry with state NEW; then the device resets.
- Shipwright boots straight into Diagnostics. It confirms the boot only after its self-test passes.
- If the self-test fails, three unconfirmed boots happen, or Back is held while waking, the other bank is selected again.

## What the installer refuses (zero writes)

Wrong chip, flash not 16 MB, no 8 MB PSRAM, any eFuse security field non-zero, a board tag naming another board, a partition
table that is not the recognised dual-OTA layout, an image without exactly one board marker, wrong chip id, bad checksum,
too large for the bank, or a non-Shipwright image in either bank that differs from the verified backup.

Hardware steps and the results to send back are listed in `ON-DEVICE-CHECKLIST.md`.

## See also

Publishing Harbor and the Dock catalogue is in [PUBLISH.md](PUBLISH.md); step-by-step guides are in [guides/](guides/).
