# BASE-ANALYSIS.md — what the sashayop1 hackiOS-iPhoneX repo actually gives us (read 2027-01-01)

Source: `refs/hackios-ios27toIPHONEx` (cloned 2027-01-01).

## It is NOT just a claim — the tooling is public
- `patches/xnu-12377-hakios.patch` — full XNU diff (xnu-12377 = Darwin 27.x base) with A11 support: `arm64e LDAPR*` emulation (`osfmk/arm64/a64emu.c`), exec_swap stubs, persona init.
- `patches/apple-d221/board.dts` + `soc.dtsi` — **iPhone X (D221AP/T8015) board + SoC device tree sources**.
- `patches/ublk.c` — Synopsys DWC2 USB gadget as block device (`/dev/ublk0`) to stream the rootfs over USB (no NAND write).
- Touch driver bringup (HIDSPI "grape", BCM15951, works with OEM and aftermarket screens), AGX G10P GPU + Metal (`hakios-metal-agx.patch`, `agx_compiler.cpp`), SMC buttons via SPMI/Dialog PMU, NVMe ANS2 driver WIP (HANDOFF_NVME.md).
- `auto_boot.py` — PongoOS loader + USB server + touch injector. `test_mod.c`/`hakios_helper.bin` — PongoOS helper.
- Claimed result: iOS 27.2 LockScreen+HomeScreen (SpringBoard) at 60 FPS on a real iPhone X.

## What is NOT in the repo (by design, legal)
- `ios27/system27-prune.apfs` (4.3 GB Darwin 27 rootfs), `flashboot.apfs`, firmware blobs (`d221_touch.bin`, `d221_agx.bin`), kernelcache binaries, DeviceTree binaries → each builder extracts them from official Apple IPSWs on their own machine (README "Usage" step 2).

## Consequence for us
The port is mostly a **build + assemble** job now:
1. XNU source `xnu-12377-hakios` + apply `patches/xnu-12377-hakios.patch` + `hakios-repo-a11.patch` → build kernel for t8015.
2. DeviceTree: use `patches/apple-d221/*.dts` (source) — and/or extract the official DTB from our 16.7.16 IPSW to cross-check addresses.
3. Rootfs: extract Darwin 27 from an official A12+ IPSW (e.g. iPhone XS iOS 27.x) — own-device licensing.
4. Boot: DFU → `auto_boot.py` (PongoOS + checkm8) → kernel → rootfs over USB UBLK.

## Open problems (from their own docs)
- arm64e userland on A11 kernel: solved via `a64emu.c` LDAPR emulation (per README).
- SEP: not exploited → no Face ID/Apple Pay/iMessage; boot flags like `cryptid=1` (as on husky port).
- Thermals: A10 iOS 26 demo was hot; A11 port claims "thermally safe DVFS P-states" but expect heat.
- NVMe internal storage: WIP → boot is USB-tethered for now.
