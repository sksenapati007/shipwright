# Recovery

Shipwright never writes the bootloader or the partition table, and never touches eFuses. The original firmware sits in its own
OTA bank. Work down this ladder; stop at the first step that works.

Paths below are for the author's Mac: repo `/Users/admin/Documents/snailos-rea/shipwright`, port `/dev/cu.usbmodem1101` (or `/dev/cu.usbmodem101` in another USB socket; run `ls /dev/cu.usbmodem*`),
backup `/Users/admin/Documents/snailos-rea/backup/x4s3-backup-1.bin`. Activate the venv first: `source .venv/bin/activate`.

## The ladder

1. **Hold Back while waking the device.** Shipwright boots the other firmware (CrossPoint) when Back is held at boot and the other bank validates.

2. **Run revert.** esptool resets the chip into download mode over USB-Serial/JTAG by itself; this works while any firmware is
running or boot-looping. It selects the non-Shipwright firmware held in the original backup (the first verified backup, which is never overwritten).
It normally writes only otadata; if that bank is damaged, revert can rewrite the bank from the backup first.

```
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 revert
```

3. **Port is absent because the device is asleep.** Press the power key (from idle light sleep this may put the device into deep sleep; if the port is still absent press it again, and the boot keeps the device awake for 5 s), wait for the port to appear (`ls /dev/cu.usbmodem*`),
and retry step 2.

4. **Manual download mode. UNVERIFIED on this board.** Hold the upper (left) side key (GPIO0) while the chip takes a
full chip reset (power-on or brown-out), then run step 2. The ESP32-S3 reads the GPIO0 strap only at a full chip reset.
A wake from deep sleep and the core reset that esptool sends over USB do not read it. This was tested on 14 Nov 2026:
holding the key during a USB reset and during a wake from deep sleep did NOT enter download mode. The X4 Classic keeps
its power latch on in CrossPoint's "off" state, and FreeInk documents no reset pinhole, so a full chip reset is hard to
make by hand. The owner's earlier recovery from a SnailOS image that did not boot used the automatic USB method of step 2.

**Verified on this unit (14 Nov 2026):** the automatic USB method of step 2. The installer entered download mode over
USB-Serial/JTAG and reset the chip back to CrossPoint five times in the first on-device session, with no key held.
Shipwright protects this path: `setup()` restores the USB-Serial/JTAG PHY first, the device does not light-sleep while a
USB host is present, and a failed USB Drive start hands the port back and restarts.

```
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 check
```

5. **Never hold the upper side key while the device restarts in normal use.** If the screen stops responding after such a restart,
the chip is in download mode. Run `status`, which resets it.

```
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 status
```

## If revert refuses

`revert` refuses (and says why) when the backed-up bank is damaged. Re-run `backup --verify-existing` against the backup file
to see which region differs.

If revert refuses because the live bank is damaged and the other bank cannot boot, it prints the manual path, which is this:
enter download mode by holding the upper side key (GPIO0) while the chip takes a hardware reset (step 4), then either
`select app0` / `select app1` for a bank that still holds a good image, or run a fresh `install` of a Shipwright image
(it needs the verified backup, which is still there).

```
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 select app0
```

As long as the bootloader and partition table are intact (the installer never touches them),
the device stays recoverable over USB.

## If an update from the SD card or Dock fails

The Update app checks the sha256 and the image before it writes. A failed or interrupted update leaves the running bank selected.
If the new bank does not boot, hold Back while waking (step 1). If that fails, use step 2.

## Facts worth knowing

- A failed or interrupted install leaves a live otadata entry pointing at a bank that still holds a bootable image; rerun `install` to finish.
- The installer only writes the otadata partition and the two OTA app banks, and only after a verified backup.
- Keep the backup file. It is the only copy of the original firmware image for this unit. Re-running `backup` never replaces it
  (later backups get timestamped names). A stale `.partial` file from an earlier session is checked and discarded if it does not
  match the device.
