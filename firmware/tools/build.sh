#!/usr/bin/env bash
# Builds the firmware (run from the firmware/ folder inside an ESP-IDF shell).
# Also enables exFAT in a project copy of ESP-IDF's FatFs, so 64 GB+ cards
# formatted exFAT work as they come.
set -euo pipefail
cd "$(dirname "$0")/.."
if [ ! -d components/fatfs ]; then
  cp -r "$IDF_PATH/components/fatfs" components/fatfs
  conf=$(find components/fatfs -name ffconf.h | head -1)
  sed -i -E 's/^#define[[:space:]]+FF_FS_EXFAT[[:space:]]+0/#define FF_FS_EXFAT 1/' "$conf"
  grep -q "define FF_FS_EXFAT 1" "$conf" && echo "exFAT enabled in $conf" || echo "warning: could not enable exFAT ($conf)"
fi
idf.py set-target esp32p4 >/dev/null 2>&1 || true
idf.py build
idf.py merge-bin -o espmaps-merged.bin
ls -la build/espmaps-merged.bin build/espmaps.bin
