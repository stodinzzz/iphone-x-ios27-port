#!/bin/bash
# Extract A11/T8015 reference material from the official 16.7.16 IPSW.
# Output goes to ./extracted/ (gitignored). NEVER commit Apple binaries.
set -euo pipefail
IPSW="${1:-iphonex-16.7.16.ipsw}"
OUT="extracted"
mkdir -p "$OUT"
unzip -o -q "$IPSW" -d "$OUT/ipsw"
# kernelcache (has symbols for t8015) — biggest .im4p usually named kernelcache.release.t8015
find "$OUT/ipsw" -iname "*kernelcache*t8015*" -exec cp {} "$OUT/kernelcache.release.t8015.im4p" \;
# DeviceTree for iPhone10,6 (D221AP)
find "$OUT/ipsw" -iname "*DeviceTree*iPhone10*" -exec cp {} "$OUT/" \; 2>/dev/null || true
# firmware blobs (touch d221_touch.bin, agx d221_agx.bin, wifi/bt...) live under Firmware/
find "$OUT/ipsw/Firmware" -iname "*d221*" -o -iname "*t8015*" 2>/dev/null | head -20
echo "Extracted to $OUT/ — convert im4p with img4tool/partial zip if needed."
