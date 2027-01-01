# PORTING.md — iOS 27 (Darwin 27) on iPhone X (iPhone10,6, A11/T8015)

Started 2027-01-01 by Nicolas. Goal: boot a Darwin 27 userland on the iPhone X via checkm8 (tethered).

## 0. Ground truth (verified 2027-01-01)

- iPhone X = iPhone10,6, SoC **T8015 (A11)**, currently iOS 16.7.16 (20H392) — **still signed** by Apple on 2027-01-01 (ipsw.me) → official restore possible; SHSH blobs must be saved NOW.
- checkm8 works on A11 (bootrom, unpatchable) → DFU mode verified on this exact device 2027-01-01 12:00 UTC (USB pid 0x05ac/0x1227 seen in macOS kernel logs).
- iOS 26 on A11: NO-GO (SEP + signed boot) per `luisfabianinsaurralde-cell/ios26-iphonex-research`.
- iOS 27 on A11: claimed PoC by `sashayop1/hackios-ios27toIPHONEx` (tools public, **rootfs not distributed** — license). Reddit r/jailbreak post by u/Any_Vermicelli_174 claims SpringBoard boot on X but publishes nothing ("license issues").
- A10 recipe exists: `amy-and-nicole/iphone-7-7p-ios-26` (iPadOS 26 + tvOS 26 kernel, SE2 system images, tethered via Mac). Note: device gets very hot.

## 1. What we need to build

1. **SoC layer `soc/t8015/`** — from the official 16.7.16 IPSW: `kernelcache.release.t8015` (symbols, MMIO addresses, IRQ numbers) + DeviceTree iPhone10,6. Base: `oosezggang/hakios-xnu-kernel` branch `common` (already ports SoCs for other devices).
2. **Device layer `device/iphone10,6/`** — panel (Samsung OLED), touch, buttons, PMIC (Apple/TS), sensors, USB. Sources: DeviceTree iPhone10,6 + Linux `linux.git` `arch/arm64/boot/dts/apple/t8015*.dts` (iPhone X support exists in mainline Linux! `t8015-j172` = iPhone X? Actually iPhone X = t8015-j172? iPhone 8 = t8015-j171, X = j172? — verify from DTS) + amy-and-nicole A10 drivers as template.
3. **Boot chain `boot/`** — checkm8 → PongoOS (or palera1n loader) → patched kernelcache → ramdisk. Tethered: Mac required at each boot.
4. **Userland** — Darwin 27 rootfs. **NOT redistributed** (Apple copyright). Each builder extracts it from an official IPSW of an A12+ device (e.g. iPhone XS iOS 27 IPSW) on their own machine — see `tools/ipsw-fetch.sh`. A11 is arm64 (not arm64e for the kernel part? iPhone X kernelcache is arm64; iOS 27 userland is arm64e → PAC issues to solve, see docs/SEP-LIMITS.md and the open question in the reddit PoC).
5. **SEP** — not exploited on A11 → no Face ID/Apple Pay/iMessage/activation. Boot may need `cryptid=1`-style flags (as on husky port).

## 2. Milestones

- [ ] M1: extract t8015 kernelcache + DTB from official 16.7.16 IPSW; dump symbols; diff vs A10 (t8010) SoC layer
- [ ] M2: XNU `soc/t8015` compiles; boots to "Hello from user space" via checkm8 on the X (no display yet)
- [ ] M3: framebuffer + panel driver (OLED) → console on screen
- [ ] M4: touch + buttons → usable
- [ ] M5: USB gadget / networking
- [ ] M6: Darwin 27 userland mounts, SpringBoard starts
- [ ] M7: Wi-Fi/BT/audio (firmware blobs from 16.7.16 IPSW)

## 3. Risks

- **Brick**: keep 16.7.16 signed + SHSH blobs; never flash unsigned SEP. checkm8 makes the device recoverable via DFU restore in most cases.
- **Heat**: A10 iOS 26 demo was "hot to the touch" — expect thermal issues; add thermal driver early (M3+).
- **Legal**: don't commit Apple binaries (kernelcache, rootfs, IPSW). Tools/scripts only.
- **arm64e/PAC**: iOS 27 userland is arm64e; A11 has PAC but the kernel side on checkm8 boots without PAC (like checkra1n). Userland PAC bypass is the open problem (reddit PoC unanswered).

## 4. Immediate next steps (2027-01-01)

1. `tools/ipsw-fetch.sh` → download official 16.7.16 IPSW (6.2 GB) — in progress
2. `tools/extract-dtb.sh` → unzip IPSW, pull `kernelcache.release.t8015` + DeviceTree, run `dtc` to decompile
3. Init `soc/t8015/addrs.h` from kernelcache symbols
4. Fork `oosezggang/hakios-xnu-kernel` → add `soc/t8015` + `device/iphone10,6`
