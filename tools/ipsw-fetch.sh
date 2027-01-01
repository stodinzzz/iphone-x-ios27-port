#!/bin/bash
# Fetch the OFFICIAL, still-signed iPhone X iOS 16.7.16 IPSW (20H392) from Apple CDN.
# Used to extract A11/T8015 kernelcache + DeviceTree + firmware blobs (reference material).
# Apple binaries are extracted LOCALLY only and never committed (see .gitignore).
set -euo pipefail
OUT="${1:-iphonex-16.7.16.ipsw}"
URL="https://updates.cdn-apple.com/2025FallFCS/fullrestores/122-77006/1158E502-D76D-4226-AA06-ED5E30CD1111/iPhone10,3,iPhone10,6_16.7.16_20H392_Restore.ipsw"
echo "Downloading 6.2 GB IPSW -> $OUT"
curl -L --fail --retry 3 -o "$OUT" "$URL"
echo "Done: $OUT ($(du -h "$OUT" | cut -f1))"
