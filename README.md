<!-- SPDX-License-Identifier: GPL-3.0-or-later -->

<div align="center">

<p>
  <img src="assets/idroid-logo.svg" alt="iDroid application icon" width="108" height="108">
</p>

# iOS Runtime Next

**Multi-device ARM64 Android compatibility, kernel safety, networking, and performance engineering fork based on [tiann/iDroid](https://github.com/tiann/iDroid).**

[![Maintainer](https://img.shields.io/badge/Maintainer-Arnob%20(%40CodeByArnob)-0A66C2?style=flat-square&logo=github)](https://github.com/CodeByArnob)
[![Releases](https://img.shields.io/badge/Releases-Download%20APK-1F6FEB?style=flat-square&logo=android)](https://github.com/CodeByArnob/iDroid/releases)
[![Branch](https://img.shields.io/badge/Branch-dev%2Fios--runtime--next-2EA043?style=flat-square&logo=git)](https://github.com/CodeByArnob/iDroid/tree/dev/ios-runtime-next)
[![Base](https://img.shields.io/badge/Upstream-tiann%2FiDroid-555555?style=flat-square)](https://github.com/tiann/iDroid)
[![License](https://img.shields.io/badge/License-GPL--3.0--or--later-blue?style=flat-square)](LICENSE)
[![Target](https://img.shields.io/badge/Target-ARM64%20Android%20(No%20Root%20%2F%20No%20Emulation)-orange?style=flat-square)](#architecture)

<p>
  <a href="https://github.com/CodeByArnob/iDroid/releases"><strong>Download APK (Releases)</strong></a> ·
  <a href="#key-engineering-improvements">Engineering Highlights</a> ·
  <a href="#architecture">Architecture</a> ·
  <a href="#verification-status">Verification Matrix</a> ·
  <a href="#building-and-testing">Build &amp; Test</a> ·
  <a href="#documentation">Documentation</a> ·
  <a href="CHANGELOG.md">Changelog</a>
</p>

</div>

---

## Overview

**iOS Runtime Next** builds upon [tiann/iDroid](https://github.com/tiann/iDroid) to run unmodified iOS user space (`iOS 27.2.1` / `24B156`) natively on ARM64 Android hardware inside a standard unprivileged app sandbox: **no root, no bootloader unlock, and no CPU emulation**.

While upstream proves the core `ikernel` (`seccomp`) architecture, real-world execution across Qualcomm Snapdragon (Adreno), MediaTek Dimensity (Mali), and Samsung Exynos hardware exposes sharp edges in SELinux-restricted DNS resolution, Private DNS / VPN handoffs, IPC bounds validation, and syscall-heavy control paths. This fork addresses those production bottlenecks methodically with clean-room C++20/Java implementations, measurable optimizations, and automated regression tests.

> **Branch & Trademark Policy:**
> - `main` mirrors upstream `tiann/iDroid` unchanged.
> - Active fork engineering lives on [`dev/ios-runtime-next`](https://github.com/CodeByArnob/iDroid/tree/dev/ios-runtime-next).
> - Per [TRADEMARKS.md](TRADEMARKS.md), iDroid's name and logo belong to the upstream project; any standalone APK published from modified fork code must use an independent app name, Android package ID, and launcher icon before release distribution.

---

## Key Engineering Improvements

### 1. Multi-Device Android Network & DNS Reliability
*Fixes systemic resolution failures on OEM ROMs where `/dev/socket/dnsproxyd` is blocked by SELinux while Android Private DNS or VPNs are active.*

- **App-UID Active Network DNS Bridge (`dns.sock`):** Added [DnsLink.java](app/src/dev/idroid/panel/DnsLink.java) and [DnsBridgeProtocol.java](app/src/dev/idroid/panel/DnsBridgeProtocol.java), launched by [NetworkLink.java](app/src/dev/idroid/panel/NetworkLink.java). Resolves inside the Android app process via `ConnectivityManager.getActiveNetwork().getAllByName()` over a peer-UID-verified local Unix socket (`4..16` worker threads), bypassing `/dev/socket/dnsproxyd` denials while respecting Android Private DNS (DoT/DoH), active VPNs, and carrier/Wi-Fi split DNS for both IPv4 and IPv6.
- **Handover Continuity:** Wired `onAvailable()` and `onCapabilitiesChanged()` in [NetworkLink.java](app/src/dev/idroid/panel/NetworkLink.java) to track active default-network switches immediately and invalidate DNS caches across transitions.
- **IPv6 (`resolve6`) & Hardened RFC 1035 Parser:** Extracted [kernel/dns_helpers.h](kernel/dns_helpers.h) and added `net.idroid.resolve6` ([kernel/bsd_sysctl.cpp](kernel/bsd_sysctl.cpp)) alongside `net.idroid.resolve4` in `resolve_host()` ([kernel/bsd_net.cpp](kernel/bsd_net.cpp)). Fixed `skip_name()` to reject reserved `0x40`/`0x80` label prefixes cleanly and distinguished authoritative `NXDOMAIN` from retryable `SERVFAIL`.

### 2. Kernel & Android Networking Optimizations
- **Zero-Syscall Literal Fast Path & Multi-Layer TTL Caching:** `resolve_host()` short-circuits IPv4/IPv6 string literals in-process via `inet_pton()`, checks a 256-entry thread-safe `DnsCache` (`30 s` positive / `2 s` negative TTL, O(1) epoch invalidation on `refresh_route()` or `network-v4` / `network-dns` updates), and warms both `AF_INET` and `AF_INET6` entries from a single `dns.sock` query alongside `DnsBridgeProtocol.Cache`.
- **Hedged Multiplexed UDP Fallback:** Replaced serial `3 s` blocking `recv()` retries in `resolve_linux_dns` with non-blocking sockets and `poll()` hedging across up to 4 nameservers (`200 ms` stagger, `2500 ms` total cap instead of up to `12 s`).
- **Interface & Route Snapshot Caching (`NetIfCache`):** Added `stat("../network-v4")`-guarded snapshot caching (`250 ms` TTL) in [kernel/bsd_if.cpp](kernel/bsd_if.cpp) to eliminate repetitive `AF_NETLINK`, `AF_INET`, and `getifaddrs()` bursts during `configd`/`SIOCGIF*` traffic.
- **UDP/QUIC Batch Syscall Fast Path:** Added `batch_socket_messages()` in [kernel/bsd_net.cpp](kernel/bsd_net.cpp) using native Linux `sendmmsg` and `recvmmsg` (`MSG_WAITFORONE`) for multi-datagram non-blocking `B_sendmsg_x`/`B_recvmsg_x` calls, hoisting invariant per-fd checks out of the batch loop.
- **Android Publisher Deduplication:** Skipped redundant temp-file writes and atomic renames in [NetworkLink.java](app/src/dev/idroid/panel/NetworkLink.java) (`inotify` storm suppression) and identical 88-byte reports in [WifiLink.java](app/src/dev/idroid/panel/WifiLink.java).

### 3. P0 Kernel IPC & MIG Memory Safety
- **Bounded MIG Reply Framing:** Extracted `Reply` and `ReplySpec` into [kernel/mig_reply.h](kernel/mig_reply.h) to prevent oversized in-kernel MIG replies from advancing `size_` past `cap_` and over-reading stack buffers in `ipc::kernel_send()`, returning bounded `36`-byte `MIG_ARRAY_TOO_LARGE` (`-307`) replies instead. Added voucher length validation in `MIG_mach_voucher_attr_command` ([kernel/mig.cpp](kernel/mig.cpp)).
- **Mach IPC Bounds & Reference-Count Hardening:** Hardened [kernel/ipc.cpp](kernel/ipc.cpp) with `< 24`-byte header validation in `copyin_msg()` and `kernel_send()`, descriptor count/buffer bounds checks (`end - p`), `copyin` error handling, `vm::map_anon` OOM guards in `finish_copyout_msg()`, non-complex `notifier` null guards, and 64-bit clamping for `dead_urefs` in `port_mod_refs()`.

### 4. Structured Engineering Audit & Roadmap
Completed a repository-wide code and issue triage baseline across kernel, GPU, networking, Android integration, and guest services:
- [AUDIT_REPORT.md](AUDIT_REPORT.md), [SOURCE_MAP.md](SOURCE_MAP.md), [KNOWN_ISSUES.md](KNOWN_ISSUES.md), [DEVICE_COMPATIBILITY.md](DEVICE_COMPATIBILITY.md), [DEVELOPMENT_PLAN.md](DEVELOPMENT_PLAN.md), and [CHANGELOG.md](CHANGELOG.md).

---

## Architecture

iOS processes execute natively on the host ARM64 CPU inside Android's sandbox while `ikernel` stands in for XNU:

```text
+-----------------------------------------------------------------------------+
| Android Host App (Java + JNI + Native Services)                             |
|  - NetworkLink / DnsLink (dns.sock active-network resolver)                 |
|  - WifiLink, AudioLink, CameraLink, BatteryLink, PanelLink, DisplayLink     |
|  - Firmware Prep: libfwprep.so (Go + cgo LZFSE)                             |
|  - Hardware GPU Host: gpu-host (reims-vgpu + metal2vulkan -> Android Vulkan)|
+--------------------------------------^--------------------------------------+
                                       | Unix sockets / memfd / AHardwareBuffer
+--------------------------------------v--------------------------------------+
| ikernel (C++20 static arm64 binary)                                         |
|  - seccomp trap dispatch (entry.S, trap.cpp)                                |
|  - BSD syscalls, sockets, NECP, cached if/routes, DNS cache (bsd_*.cpp)     |
|  - Mach IPC, shared arena shm, bounded MIG, VM, IOKit, IOSurface            |
+--------------------------------------^--------------------------------------+
                                       | Unmodified arm64/arm64e syscalls
+--------------------------------------v--------------------------------------+
| iOS User Space (iOS 27.2.1 / 24B156 + Guest Bridges)                        |
|  - launchd, configd, mDNSResponder, SpringBoard, WebKit, third-party IPAs   |
|  - Guest daemons/drivers (guest/dns, audio, camera, clipboard, installer)   |
+-----------------------------------------------------------------------------+
```

For subsystem file mappings see [SOURCE_MAP.md](SOURCE_MAP.md) and [docs/architecture.md](docs/architecture.md).

---

## Verification Status

> **Policy:** Only checks executed against current code are marked **PASS**. Components requiring unattached physical Android hardware or macOS Xcode SDK are explicitly disclosed as **UNTESTED**.

| Component / Suite | Environment | Status | Scope Verified |
| --- | --- | --- | --- |
| `ikernel` (`CMake` + `Ninja`, `arm64-v8a`) | Windows + NDK `28.2` | **PASS** | All targets compile & link cleanly after commit `2350bc3` |
| `dnstest` (`kernel/dns_helpers.h`) | WSL2 `g++` + NDK `arm64` link | **PASS** | `24/24` checks: `skip_name`, `A`/`AAAA` parse, `NXDOMAIN`/`SERVFAIL`, `DnsCache` |
| `migtest` (`kernel/mig_reply.h`) | WSL2 `g++` + NDK `arm64` link | **PASS** | `26/26` checks: normal/oversized replies, `-307` fallback, wrap/tiny buffer guards |
| `DnsBridgeProtocolTest`, `NetworkReportTest`, `NetworkSummaryTest` | Java 8 bytecode (`javac`/`java`) | **PASS** | Wire encoding/decoding, address family filtering, LRU + TTL cache, summaries |
| `fdtest`, `machotest`, `sysctltest`, `xattrtest`, `triagelogtest.sh` | WSL2 Ubuntu (`x86_64`) | **PASS** | All host-runnable assertions pass cleanly |
| Python test & hygiene suites (`tests/host`, `scripts`, translations, patches) | WSL2 Ubuntu | **PASS** | `15` + `34` + `7` unit tests, translation check, `85` GPU patches clean |
| `tools/fwprep` Android build & `aea` tests | Windows + NDK `28.2` + Go | **PASS** | `build/android/fwprep` built; `go test ./aea/...` passed |
| `socktest`, `msgtest`, `DnsLink` live device networking (Private DNS / VPN / Cellular) | Android ARM64 hardware | **UNTESTED (HW)** | NDK `arm64` binaries linked cleanly; device/emulator runtime not available here |
| `guest/` (`audio`, `camera`, `dns`, `installer`, `share`), `tests/guest/`, `tests/abi/` | macOS + Xcode iOS SDK | **UNTESTED (SDK)** | Require macOS Xcode iOS SDK and arm64 target execution |

---

## Building and Testing

### Prerequisites
- Android NDK (`28.2` or `29.x`) and Android SDK (`build-tools`, `android-36`/`37`)
- `cmake`, `ninja`, `go`, `python3`, `jdk` 8+
- macOS with Xcode iOS SDK (optional, required for `guest/` and `tests/guest/`)

### Key Commands

```sh
# Build ikernel (arm64-v8a static binary)
scripts/build.sh

# Build firmware preparation tool (host + Android)
scripts/build-fwprep.sh

# Run host-side C++, Java, translation, and wrapper unit tests
scripts/test-host.sh

# Verify translations and GPU patch series hygiene
python3 scripts/check-translations.py
python3 scripts/check-pr-hygiene.py
```

For full Android APK assembly, GPU build (`reims-vgpu` / `metal2vulkan`), and debugging flags (`--log`, `scripts/sym.sh`), see [docs/building.md](docs/building.md), [docs/development.md](docs/development.md), and [gpu/README.md](gpu/README.md).

---

## System Requirements

| Requirement | Baseline Floor |
| --- | --- |
| **CPU** | ARM64 (`arm64-v8a`) with LSE atomics (`atomics` in `/proc/cpuinfo`; no Cortex-A53/A73) |
| **Linux Kernel** | `4.19+` without PAuth (`MAP_FIXED_NOREPLACE`), or `5.13+` / backported `PR_PAC_SET_ENABLED_KEYS` with PAuth |
| **Memory** | `6 GB` RAM minimum (`8 GB` recommended; `4 GB` experimental) |
| **Storage** | `~50 GB` free space for iOS setup (`~11 GB` firmware + extracted rootfs/Data volume) |
| **GPU** | Optional: Android 11+ with compatible Vulkan driver (`Metal -> Vulkan`); CPU fallback otherwise |
| **Firmware** | Unmodified iOS `27.2.1` IPSW downloaded directly from Apple or supplied locally (no Apple software in Git) |

---

## Documentation

### Fork Engineering & Planning
| Document | Purpose |
| --- | --- |
| [CHANGELOG.md](CHANGELOG.md) | Complete fork changelog, maintainer notes, and verification scope |
| [AUDIT_REPORT.md](AUDIT_REPORT.md) | Baseline audit findings across kernel, GPU, networking, Android, and guest services |
| [SOURCE_MAP.md](SOURCE_MAP.md) | Module-by-module source tree map across `kernel/`, `gpu/`, `app/`, `guest/`, and `tools/` |
| [KNOWN_ISSUES.md](KNOWN_ISSUES.md) | Tracked engineering issues (`KI-01`..`KI-05`) synced with upstream reports |
| [DEVICE_COMPATIBILITY.md](DEVICE_COMPATIBILITY.md) | SoC, kernel, memory, and Vulkan capability requirements matrix |
| [DEVELOPMENT_PLAN.md](DEVELOPMENT_PLAN.md) | Phased engineering roadmap (`Phase Zero` through `Phase Seven`) |

### Core Architecture & Contribution Guides
| Document | Purpose |
| --- | --- |
| [docs/architecture.md](docs/architecture.md) | System internals, `ikernel` subsystem design, and host links |
| [docs/building.md](docs/building.md) | Toolchains, APK packaging, and firmware staging |
| [docs/development.md](docs/development.md) | `ikernel` flags, `IDROID_TARGET`, and debugging workflows |
| [gpu/README.md](gpu/README.md) | Metal-to-Vulkan translation stack, patch workflow, and benchmarks |
| [KNOWN-ISSUES.md](KNOWN-ISSUES.md) | Upstream `tiann/iDroid` hardware & bug reference |
| [CONTRIBUTING.md](CONTRIBUTING.md) | GPL-3.0 licensing rules, DCO sign-off (`git commit -s`), and clean-room policy |
| [TRADEMARKS.md](TRADEMARKS.md) | Upstream name and artwork rules |

---

## Legal & License

This project contains **zero Apple firmware, binaries, libraries, private keys, or APSL source code**. System call and MIG tables in `kernel/gen/` are generated strictly for interface compatibility. iOS and iPhone are trademarks of Apple Inc.; Android is a trademark of Google LLC.

- **License:** Free software under the [GNU General Public License v3.0 or later](LICENSE) (`SPDX-License-Identifier: GPL-3.0-or-later`).
- **Third-Party Licenses:** `gpu/patches/` and `gpu/bundle/compat/` carry `GPL-2.0-or-later OR LGPL-3.0-or-later` (`reims-vgpu` / `metal2vulkan`); `tools/fwprep/aea/` is MIT-licensed ([LICENSE](tools/fwprep/aea/LICENSE)).
- **Contributions:** All commits carry Developer Certificate of Origin sign-off (`Signed-off-by:`). See [CONTRIBUTING.md](CONTRIBUTING.md).
- **Attribution:** Forked from [tiann/iDroid](https://github.com/tiann/iDroid); Copyright (C) 2026 the iDroid authors and fork contributors.
