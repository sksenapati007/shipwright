# Installing Shipwright OS (Xteink X4 Classic)

Read `RECOVERY.md` first. Keep it open while you install.

## What the installer does

1. It reads the device. This step only reads.
2. It makes a verified full backup.
3. It writes the Shipwright image into the spare OTA bank only.
4. It selects the new bank with one otadata write.

CrossPoint stays in its own bank. The old firmware is always one `revert` away.
The installer never writes the bootloader or the partition table. It never touches eFuses.
No flag skips the backup or the preflight.

## Requirements

- A Mac with Python 3.12. The repo is at `/Users/admin/Documents/snailos-rea/shipwright`.
- A USB cable to the X4. The device appears as `/dev/cu.usbmodem1101`. Check with `ls /dev/cu.usbmodem*` while the device is awake.
- An image built for this board:
  - `dist/shipwright-x4c-bringup.bin` is the small bring-up image. Use it first.
  - `dist/shipwright-x4c.bin` is the full image. `scripts/release.sh` builds it.
- A microSD card (FAT32) for books, ships and `/data`.

## Prepare

Run all commands from the repo root. Keep the venv active.

```
cd /Users/admin/Documents/snailos-rea/shipwright
source .venv/bin/activate
python -m pip install -r tools/requirements.txt
```

Close any serial monitor before you run the installer.

## Steps

### 1. Read-only preflight

The preflight checks the chip, flash size, PSRAM, eFuses, partition table and board tag.
Exit code 1 means it refused. Nothing was written.

```
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 check
```

If the live firmware has no board tag, the preflight refuses. Add `--i-confirm-board x4c` only when you are sure the device is an X4 Classic.

### 2. Verified backup

Make a fresh backup. The installer reads the whole 16 MB twice and compares chunk hashes.

```
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 backup
```

You can also verify an existing backup file against one fresh read. Every region except `nvs` must match.

```
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 backup --verify-existing /Users/admin/Documents/snailos-rea/backup/x4s3-backup-1.bin
```

The first verified backup for this device is the original. It is never overwritten: a later `backup` is saved under a
timestamped name (`flash-16mb-<time>.bin`) and does not change what `revert` restores. Keep the backup folder. It holds the
only copy of the original firmware for this unit.

### 3. Install

The installer writes only the spare bank. It writes in 1 MB pieces. It reads each piece back and compares the hash. It writes otadata last.

```
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 install dist/shipwright-x4c-bringup.bin
```

Use the full image the same way:

```
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 install dist/shipwright-x4c.bin
```

If both banks hold a bootable image, the installer refuses. Pass `--replace-fallback` only when you accept that it replaces the fallback image.

### 4. Look at the result

```
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 status
```

### 5. Go back, or pick a bank

`revert` selects the non-Shipwright firmware from the original backup again. It normally writes otadata only; if that bank
is damaged it rewrites the bank from the backup first.

```
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 revert
```

`select` picks a bank by hand. It writes otadata only, and only after that bank validates.

```
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 select app0
```

## What a good install looks like

- The installer reports the target bank, each verified 1 MB piece, and a new otadata entry with state NEW. Then the device resets.
- The bring-up image boots into Diagnostics. The full image boots to Home.
- Shipwright confirms the boot only after its self-test passes.
- If the self-test fails, or three boots stay unconfirmed, or you hold Back while waking, the other bank is selected again.

## What the installer refuses (zero writes)

- Wrong chip.
- Flash is not 16 MB.
- No 8 MB PSRAM.
- Any eFuse security field is not 0.
- A board tag that names another board.
- A partition table that is not the recognised dual-OTA layout.
- An image without exactly one board marker, with the wrong chip id, with a bad checksum, or too large for the bank.
- A non-Shipwright image in either bank that differs from the verified backup.

## Later updates

After the first install you do not need a cable.

- Copy `dist/shipwright-x4c.bin` to the card as `/update/shipwright.bin`, and copy `dist/shipwright-x4c.bin.sha256` to `/update/shipwright.bin.sha256`. The device reads only the first 64 hex characters of the .sha256 file, so the filename inside it does not matter. Without the .sha256 file the update is refused ("Checksum file missing"). Open the Update app.
- Or open the Update app and choose the Dock `firmware` entry.

Both ways check the sha256 and the image before they write. A failed update leaves the running bank selected.

## Next

The hardware checks and the results to send back are in `ON-DEVICE-CHECKLIST.md`.
Publishing Harbor and the Dock catalogue is in [PUBLISH.md](PUBLISH.md). Step-by-step guides are in [guides/](guides/).
