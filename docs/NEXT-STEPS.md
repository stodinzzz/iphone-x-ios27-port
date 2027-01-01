# NEXT-STEPS.md — build plan (2027-01-01)

## Done today
- [x] Repo `stodinzzz/iphone-x-ios27-port` created + scaffold pushed (README, PORTING.md, BASE-ANALYSIS.md, tools/)
- [x] Official iPhone X iOS 16.7.16 IPSW (20H392, signed) downloaded (6.17 GB) → extracted `kernelcache.release.t8015.im4p` (18 MB) + `DeviceTree.d221ap.im4p` (34 KB) + D221 firmwares (Multitouch, CallanFirmware, SEP) → `extracted/` (gitignored)
- [x] Reference bases cloned in `refs/`: hakios-xnu (oosezggang/common), hackios-ios27toIPHONEx (sashayop1 — has XNU patches + apple-d221 dts), iphone-7-7p-ios-26 (amy-and-nicole)
- [x] Base analysis: sashayop1 repo contains the FULL toolchain (patches/xnu-12377-hakios.patch, patches/apple-d221/{board.dts,soc.dtsi}, ublk.c USB block device, auto_boot.py PongoOS loader, touch/AGX drivers). Only the Darwin 27 rootfs is not redistributed (legal).

## Next
1. Download `xnu-12377.tar.gz` from opensource.apple.com (in progress) → `xnu-src/`
2. Apply `refs/hackios-ios27toIPHONEx/patches/xnu-12377-hakios.patch` + `hakios-repo-a11.patch` to xnu-src
3. Add `soc/t8015` (addresses from kernelcache symbols + apple-d221/soc.dtsi) and `device/iphone10,6` (board.dts)
4. Build kernel for t8015 (hakios build system or direct make like checkra1n) → `ios27/mach.development`
5. Get Darwin 27 rootfs from an official A12+ iOS 27 IPSW (own device, legal) → `ios27/system27-prune.apfs` — NOT committed
6. DFU the iPhone X (verified working 2027-01-01) → `python3 refs/hackios-ios27toIPHONEx/auto_boot.py`
7. Iterate: framebuffer → touch → SpringBoard

## Safety
- SHSH blobs for 16.7.16 must be saved NOW (still signed) → tsssaver/Legacy iOS Kit
- DFU restore always possible via Finder (16.7.16 signed)
- Work on a dev X if possible; the daily X stays stock until M2 boots

## Update 2027-01-01 14:05 UTC
- [x] xnu-12377.121.6 source from github.com/apple-oss-distributions/xnu (tag xnu-12377.121.6)
- [x] sashayop1 xnu-12377-hakios.patch applied to xnu-src via tools/apply_loose_patch.py → 11 A11 driver files created (apple_agx.c 1878L, apple_touch.c 1427L, apple_nvme.c 1183L, ublk.c, apple_smc.c, psci_smp.c, BoardGPU.cpp…), bsd/conf/files patched, 0 failed
- [x] hakios-xnu (oosezggang, common, full history) as build base → working copy at ../hakios, branch `iphone-x-d221`, board `pexpert/boards/apple-d221/` created from sashayop1 dts
- [x] official 16.7.16 IPSW extracted: kernelcache.release.t8015.im4p (18 MB), DeviceTree.d221ap.im4p (34 KB), D221 firmwares
- [ ] map A11 drivers into hakios bsd/dev/board/{core,gpu,input,...} layout
- [ ] makedefs/assemble.sh → build tree → makedefs/deps/stage1.sh (host tools) → make kernel t8015
- [ ] rootfs: extract Darwin 27 from official A12+ iOS 27 IPSW (own device)
- [ ] boot on X via DFU + auto_boot.py
