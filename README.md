# iphone-x-ios27-port

Port of **iOS 27 (Darwin 27 / hackiOS XNU)** to the **iPhone X (iPhone10,6 — A11 Bionic, T8015)**, booting via the **checkm8 bootrom exploit** (DFU + PongoOS).

> ⚠️ **Experimental, tethered, no SEP.** Every boot requires a Mac + checkm8. No Face ID / Apple Pay / iMessage (SEP not exploited on A11). Device may overheat (see Diego's iPhone 7 iOS 26 demo). Risk of brick — keep SHSH blobs for iOS 16.7.16 (20H392, still signed 2027-01-01) as a safety net, and consider a dev unit instead of a daily driver.

## Status (2027-01-01)

- [x] Repo created, reference bases cloned (`refs/`)
- [ ] iPhone X 16.7.16 IPSW downloaded (official, signed) → extract `kernelcache.release.t8015` + DeviceTree iPhone10,6
- [ ] A11/T8015 SoC layer in XNU (based on `oosezggang/hakios-xnu-kernel` `common` branch)
- [ ] iPhone10,6 device layer (panel OLED, touch, buttons, PMIC, sensors)
- [ ] Boot chain: checkm8 → PongoOS → custom kernel → Darwin 27 userland
- [ ] iOS 27 rootfs (licensing: NOT redistributed — see docs/LEGAL.md)

## Reference bases

| Repo | What it gives us |
|---|---|
| `oosezggang/hakios-xnu-kernel` (branch `common`) | XNU source + hackiOS loader/drivers (proven on Pixel/Android, iOS 16 SpringBoard on husky) |
| `sashayop1/hackios-ios27toIPHONEx` | Claimed Darwin 27.2 boot to SpringBoard on iPhone X (tools/scripts; rootfs NOT included — license) |
| `amy-and-nicole/iphone-7-7p-ios-26` | A10 port method for iOS 26 (iPadOS 26/tvOS 26 kernel + SE2 system images) — closest recipe for a tethered port |
| Apple IPSW `iPhone10,3,iPhone10,6_16.7.16_20H392_Restore.ipsw` | Official A11 kernelcache + DeviceTree (symbols, addresses, devicetree for iPhone10,6) |

## Why not iOS 26 on X?

`luisfabianinsaurralde-cell/ios26-iphonex-research` concludes **NO-GO** for a real iOS 26 system on A11 under current conditions (SEP + signed boot chain). iOS 27 via hackiOS/checkm8 is the only claimed path for A11 (tethered).

## Layout

```
device/iphone10,6/   device tree + board config + drivers (panel, touch, PMIC, sensors)
soc/t8015/           SoC layer: addresses, IRQ, clocks, MMIO (from 16.7.16 kernelcache/DeviceTree)
boot/                checkm8/PongoOS boot chain scripts
tools/               ipsw extraction, dtb parsing, kernelcache dump
docs/                PORTING.md, ARCHITECTURE.md, A10-TO-A11-DELTAS.md, SEP-LIMITS.md, LEGAL.md
refs/                (local only, not committed) cloned reference repos
```

## Quick start (when boot chain exists)

```bash
# 1. put iPhone X in DFU (verified working 2027-01-01: vol+ quick, vol- quick, power until screen off, +vol- 5s, release power, keep vol- 10s)
# 2. from this repo:
./boot/boot.sh   # checkm8 -> PongoOS -> kernel -> darwin27
```

## License

Code: MIT (this repo). Apple iOS binaries/rootfs: **not redistributed** — see `docs/LEGAL.md`.
