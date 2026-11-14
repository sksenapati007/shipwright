// Device card probes, read-only: capacity from SDCardManager, file system type from the volume's first sector (the
// boot sector, or the MBR and then the first partition's boot sector). Sector reads go through the block device the
// mounted volume already uses; nothing is written.
#include <SDCardManager.h>
#include <stdio.h>
#include <string.h>

#include "sys/cardcheck.h"

namespace sys::cardcheck {

namespace {
const char* fs_from_boot_sector(const uint8_t* s) {
  if (s[510] != 0x55 || s[511] != 0xAA) return nullptr;
  if (!memcmp(s + 3, "EXFAT   ", 8)) return "exFAT";
  if (!memcmp(s + 0x52, "FAT32   ", 8)) return "FAT32";
  if (!memcmp(s + 0x36, "FAT16   ", 8)) return "FAT16";
  if (!memcmp(s + 0x36, "FAT12   ", 8)) return "FAT12";
  return nullptr;
}
}  // namespace

bool platform_info(Info* out) {
  if (!out) return false;
  memset(out, 0, sizeof *out);
  snprintf(out->fs, sizeof out->fs, "unknown");
  out->total = SdMan.sdTotalBytes();
  out->known = out->total > 0;
  FsBlockDeviceInterface* dev = SdMan.rawBlockDevice();
  if (dev) {
    static uint8_t sec[512];
    if (dev->readSector(0, sec)) {
      const char* t = fs_from_boot_sector(sec);
      if (!t && sec[510] == 0x55 && sec[511] == 0xAA) {  // an MBR: follow its first partition
        const uint32_t lba = sec[0x1BE + 8] | (sec[0x1BE + 9] << 8) | (sec[0x1BE + 10] << 16) | ((uint32_t)sec[0x1BE + 11] << 24);
        if (lba > 0 && dev->readSector(lba, sec)) t = fs_from_boot_sector(sec);
      }
      if (t) snprintf(out->fs, sizeof out->fs, "%s", t);
    }
  }
  return out->known;
}

// ponytail: the SDMMC driver reports no card-detect line, so presence is unknown on the device; see cardcheck.h.
Presence platform_presence() { return Presence::Unknown; }
bool platform_free_override(uint64_t*) { return false; }

}  // namespace sys::cardcheck
