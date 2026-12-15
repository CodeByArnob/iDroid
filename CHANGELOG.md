<!-- SPDX-License-Identifier: GPL-3.0-or-later -->

# Changelog - iOS Runtime Next

Maintained by **Arnob ([@CodeByArnob](https://github.com/CodeByArnob))** on branch [`dev/ios-runtime-next`](https://github.com/CodeByArnob/iDroid/tree/dev/ios-runtime-next), forked from [`tiann/iDroid`](https://github.com/tiann/iDroid) at `aece28c4397b62867bc1e15aee2493803c16ffad` (`main`).

---

## [v0.9.1-next] - 2026-12-15

### Added
- **Independent Fork Identity & Signed Release Packaging (`TRADEMARKS.md`):**
  - Migrated Android package ID and Java package from `dev.idroid.panel` to `dev.arnob.iosruntimenext` across Manifest, Java sources, JNI (`app/jni/display.c`), shortcuts, tests, and helper scripts.
  - Changed app label to **iOS Runtime Next**, created independent geometric launcher vectors (`ic_launcher_foreground.xml`, `ic_launcher_monochrome.xml`, `assets/iosruntimenext-logo.svg`) and `BootAnimation.java`, and pointed `UpdateCheck.REPO` to `CodeByArnob/iDroid`.
  - Updated `.github/workflows/apk.yml` and `scripts/build-apk.sh` for fork CI (`dev/ios-runtime-next`, `v*` tags, `workflow_dispatch`, optional macOS `ios` runner, and independent signing key support).
- **App-side Active Network DNS Bridge (`dns.sock`):** Added `app/src/dev/arnob/iosruntimenext/DnsLink.java` and `app/src/dev/arnob/iosruntimenext/DnsBridgeProtocol.java`, started by `NetworkLink.start()`. Resolves hostnames through Android's `ConnectivityManager.getActiveNetwork().getAllByName()` inside the app UID to bypass `/dev/socket/dnsproxyd` SELinux denials on restricted devices while honoring Android Private DNS (DoT/DoH), active VPNs, and carrier/Wi-Fi split DNS for both IPv4 and IPv6.
- **IPv6 Lookup Support & Hardened DNS Helpers:** Added `kernel/dns_helpers.h` and exposed `net.idroid.resolve6` (`kernel/bsd_sysctl.cpp`) alongside `net.idroid.resolve4` via shared `resolve_host()` in `kernel/bsd_net.cpp`.
- **Bounded MIG Reply Helper:** Extracted `Reply` and `ReplySpec` into `kernel/mig_reply.h`.
- **Engineering & Compatibility Documentation:** Added [AUDIT_REPORT.md](AUDIT_REPORT.md), [SOURCE_MAP.md](SOURCE_MAP.md), [KNOWN_ISSUES.md](KNOWN_ISSUES.md), [DEVICE_COMPATIBILITY.md](DEVICE_COMPATIBILITY.md), and [DEVELOPMENT_PLAN.md](DEVELOPMENT_PLAN.md).
- **Regression & Unit Tests:** Added `tests/host/migtest.cpp`, `tests/host/dnstest.cpp`, and `tests/android/DnsBridgeProtocolTest.java`, extended `tests/host/msgtest.cpp` and `tests/host/socktest.cpp`, and registered them in `scripts/test-host.sh`, `scripts/test_host_wrapper.py`, and `.github/workflows/test.yml`.

### Fixed
- **P0 MIG Reply Overflow & Mach IPC Bounds (`kernel/mig_reply.h`, `kernel/mig.cpp`, `kernel/ipc.cpp`):**
  - Prevented oversized MIG replies from advancing `size_` past `cap_` and over-reading stack buffers in `ipc::kernel_send()`, returning bounded 36-byte `MIG_ARRAY_TOO_LARGE` (`-307`) replies cleanly.
  - Added `rq.data_size` bounds checks in `MIG_mach_voucher_attr_command`.
  - Added `< 24`-byte header checks in `ipc::copyin_msg` and `kernel_send`, per-descriptor bounds checks (`end - p`), `copyin` error handling, `vm::map_anon` OOM checks in `finish_copyout_msg`, non-complex `notifier` null guards, and 64-bit clamping for `dead_urefs` in `port_mod_refs`.
- **Network Handovers & DNS Parser Bugs (`app/NetworkLink.java`, `kernel/dns_helpers.h`, `kernel/bsd_net.cpp`):**
  - Added `onAvailable` and `onCapabilitiesChanged` overrides in `NetworkLink.java` so network transitions update active state and flush DNS caches immediately.
  - Fixed RFC 1035 `skip_name()` to reject reserved label types (`0x40` / `0x80`) cleanly instead of treating them as extended lengths, and treated authoritative `NXDOMAIN` vs retryable `SERVFAIL` distinctly.

### Optimized
- **Zero-Syscall Literal Fast Path & Multi-Layer DNS TTL Cache:** Added in-process `inet_pton` literal resolution and a 256-entry bounded DNS cache (`30 s` positive / `2 s` negative TTL) in both `DnsBridgeProtocol.Cache` and `kernel/dns_helpers.h` (`DnsCache`), warmed for both IPv4 and IPv6 on a single `dns.sock` call and invalidated in O(1) on `network-v4` / `network-dns` / NECP route changes.
- **Multiplexed Non-Blocking UDP Fallback:** Replaced sequential 3-second blocking UDP retries in `resolve_linux_dns` with `poll()` multiplexing across nameservers (`200 ms` stagger hedging, `2500 ms` total deadline).
- **Interface & Route Snapshot Caching (`kernel/bsd_if.cpp`):** Added `NetIfCache` keyed on `stat("../network-v4")` metadata (`250 ms` TTL) to eliminate redundant `AF_NETLINK`, `AF_INET`, and `getifaddrs()` syscalls during burst queries.
- **UDP/QUIC Batch Fast Path (`kernel/bsd_net.cpp`):** Added `batch_socket_messages()` using Linux `sendmmsg` / `recvmmsg` (`MSG_WAITFORONE`) for multi-datagram non-blocking `B_sendmsg_x` / `B_recvmsg_x` batches and hoisted invariant per-fd checks out of batch loops.
- **Android Publisher Deduplication (`NetworkLink.java`, `WifiLink.java`):** Avoided rewriting/renaming unchanged `network-v4` / `network-dns` files and re-emitting identical 88-byte `wifi.sock` payloads.

### Verification Disclosure
- Verified on x86_64 Windows + WSL2 Ubuntu host (`ikernel` CMake/NDK `28.2` build, `dnstest` `24/24`, `migtest` `26/26`, `DnsBridgeProtocolTest`, `NetworkReportTest`, `NetworkSummaryTest`, `tests/host` `unittest`, `scripts` `unittest`, `scripts/check-translations.py`, `scripts/check-pr-hygiene.py`).
- Physical Android device execution (`dns.sock` against live Private DNS / VPN / Wi-Fi-to-cellular transitions, arm64 `socktest`/`msgtest`) and macOS Xcode `guest/` components remain **UNTESTED** due to lack of attached Android hardware and macOS SDK in this build environment.
