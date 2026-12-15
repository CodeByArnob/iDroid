<!-- SPDX-License-Identifier: GPL-3.0-or-later -->

# iOS Runtime Next: Known Issues Ledger

Note: Upstream's user-facing document remains at [KNOWN-ISSUES.md](KNOWN-ISSUES.md). This file tracks engineering issues verified against current `main` (`aece28c4397b62867bc1e15aee2493803c16ffad`) and recent upstream `tiann/iDroid` issue reports.

---

## Top 5 Highest-Priority Unresolved Compatibility Problems

### KI-01: MIG Reply Overflow & Mach IPC Memory-Safety Bugs (`P0`)
- **Problem description:** In-kernel MIG replies exceeding 4608 bytes advance `size_` past `cap_` and pass the oversized length to `ipc::kernel_send()` / `copyin_msg()`, reading past the stack buffer (`reply[]`). Separately, `copyin_msg` advances descriptor pointers before checking `end`, skips `vm::range_in_guest` on OOL pointers, `port_mod_refs` underflows `dead_urefs`, `kernel_send` dereferences null `m->descs` when `notifier != 0`, and `iokit::Reader` / `g_ool` lack bounds checks and thread synchronization.
- **Affected source files:** `kernel/mig.cpp`, `kernel/mig_reply.h`, `kernel/ipc.cpp`, `kernel/iokit.cpp`.
- **Evidence:** `kernel/mig.cpp:152-169, 808-809` (pre-fix); `kernel/ipc.cpp:1104-1189, 1303-1317, 2453-2504, 2817-2820, 2871-2878` (pre-fix); `kernel/iokit.cpp:1336-1382, 1409-1416`.
- **Reproduction procedure:** Send a Mach message with `bits & 0x80000000u` and descriptor count exceeding buffer length, call `mach_port_mod_refs` with `delta = -2` on `dead_urefs = 1`, or trigger concurrent IOKit MIG OOL replies.
- **Root cause:** Missing capacity/overflow guards in `mig::Reply`, missing per-descriptor bounds checks and `dead_urefs` underflow validation in `ipc.cpp`, unsynchronized `iokit::g_ool`.
- **Proposed fix:** Clamp/reject oversized `mig::Reply` objects (`kernel/mig_reply.h`), validate descriptor bounds and `dead_urefs` in `ipc.cpp`, add bounds checks to `iokit::Reader` and make `g_ool` per-thread/per-call.
- **Regression test:** `tests/host/migtest.cpp`, `tests/host/msgtest.cpp`, and `tests/host/iokittest.cpp`.
- **Priority:** P0 (Critical).
- **Verification status:** **PARTIAL**: `mig.cpp` (`Reply` + `MIG_mach_voucher_attr_command`) and `ipc.cpp` (`copyin_msg`, `finish_copyout_msg`, `port_mod_refs`, `kernel_send`) fixed and verified via `migtest` host execution (`migtest: all ok`) + NDK `28.2` build (`ikernel`, `msgtest`, `migtest`); `iokit.cpp` (`AUD-03`) and arm64 device execution of `msgtest` remain open/untested.

---

### KI-02: GPU Host Synchronization, `DisplayOut` Lock Contention, & Vulkan 1.1/1.2 Adapter Safety (`P1`)
- **Problem description:**
  - `DisplayOut::image_available` holds `lock_` across a 200 ms `poll()` on PanVK acquire fences, stalling display callbacks and `link_loop`.
  - `Host::dump` (`SIGUSR1`) acquires `present_lock_` and `surface_lock_` while holding `lock_`, inverting lock ordering.
  - `Host::surface_lock` deletes active write tracking after 5 s timeout; `Host::dispatch` checks `usage == kShaderRead` instead of bitmask `& kShaderRead` and omits `SubmitBatch`.
  - `kernel/gpu.cpp` `surface_ram()` stores an un-duped `g_ram_fd` (`< 1024`), permanently caches `-2` on failure, and does not reset on `fork`/`reset`.
  - `vulkan_adapt.c` calls `CmdEndRenderPass2` even when `CmdBeginRendering` failed `CreateFramebuffer`, disables `VkPipelineCache` for extended-dynamic-state pipelines, and over-claims `shaderTerminateInvocation` / `shaderZeroInitializeWorkgroupMemory`.
  - Upstream open issues: completion-wait slowness (#671 / #2146 / #2150 / #2185), Adreno 730 pipeline failures (#2136), SM7750 host exit (#2075), Adreno 840 `Gap::HeapTexture` and `YCBCR8_444_2P` precision (`gpu/README.md:456-463`).
- **Affected source files:** `gpu/host/display_out.hpp`, `gpu/host/gpu-host.cpp`, `gpu/host/vulkan_adapt.c`, `kernel/gpu.cpp`.
- **Evidence:** `display_out.hpp:217-250`; `gpu-host.cpp:657-673, 1696-1702, 2827-2870, 3255, 3268`; `kernel/gpu.cpp:720-766, 945-970`; `vulkan_adapt.c:1012-1029, 1347, 2276, 2281`.
- **Reproduction procedure:** Run PanVK with slow acquire fences; send `SIGUSR1` during active `surface_lock`/`present`; submit `SubmitBatch` on `ShaderRead | PixelFormatView` IOSurface texture; boot on Vulkan 1.1/1.2 GPU lacking `zeroInitializeWorkgroupMemory`.
- **Root cause:** Lock-scope/ordering bugs in `gpu-host`/`DisplayOut`, un-masked texture usage check, un-duped/un-reset `g_ram_fd`, and adapter error-path desync.
- **Proposed fix:** Fix lock ordering and drop `lock_` around `poll()` in `DisplayOut`, fix bitmask check and `SubmitBatch` sync, dup `g_ram_fd >= fileport::kPrivate`, guard `c->rendering` in `vulkan_adapt.c` and gate features on driver queries.
- **Regression test:** `tests/host/vulkanadapttest.c`, `gpu/tests/regress.sh`, `gpu/tests/stress.sh`.
- **Priority:** P1 (High).
- **Verification status:** Confirmed in source; physical GPU validation UNTESTED.

---

### KI-03: Network & DNS Reliability Gaps (IPv6, Private DNS Fallback, Loopback Socket Re-Use, DNS Parser) (`P1`)
- **Problem description:**
  - `idroid-dns` previously returned empty `AAAA` records and Android devices with SELinux-restricted `/dev/socket/dnsproxyd` + Private DNS (empty `network-dns`) failed all name resolution (`#1469`, `#1912`, `#2006`, `#2135`), while `resolve4_linux_dns` stalled sequentially up to 3s per nameserver and lacked `(b & 0xc0)` reserved label rejection.
  - `NetworkLink` omitted `onAvailable` / `onCapabilitiesChanged` callbacks and re-wrote/renamed identical route & DNS files, while `WifiLink` re-sent identical 88-byte reports and `bsd_if.cpp` (`net_if_info`) + `bsd_net.cpp` (`sendmsg_x`/`recvmsg_x`, DNS lookups) ran uncached on hot paths.
  - `lo_route` converts UDP sockets touching `127.0.0.1:<1024>` to `AF_UNIX`, returning `ENETUNREACH` (`916`) if reused externally.
- **Affected source files:** `kernel/bsd_net.cpp`, `kernel/dns_helpers.h`, `kernel/bsd_if.cpp`, `kernel/bsd_sysctl.cpp`, `guest/dns/idroid-dns.c`, `app/src/dev/idroid/panel/{NetworkLink,DnsLink,DnsBridgeProtocol,WifiLink}.java`.
- **Evidence:** `kernel/bsd_net.cpp`, `kernel/bsd_if.cpp`, `guest/dns/idroid-dns.c:103, 168`, `NetworkLink.java`, `DnsLink.java`.
- **Proposed fix:** Android `DnsLink` (`dns.sock`) active-network resolver (bypassing `dnsproxyd` SELinux denials and supporting Private DNS + VPN + IPv4/IPv6), `net.idroid.resolve6`, multiplexed hedged UDP DNS + fixed `skip_name`, bounded TTL `DnsCache` + `NetIfCache`, `sendmmsg`/`recvmmsg` batching, and `NetworkLink`/`WifiLink` deduplication.
- **Regression test:** `tests/host/dnstest.cpp`, `tests/host/socktest.cpp`, `tests/android/DnsBridgeProtocolTest.java`, `tests/guest/network.c`, `tests/guest/dnslookup.c`.
- **Priority:** P1 (High).
- **Verification status:** **PARTIAL / ANDROID & KERNEL FIXES VERIFIED ON HOST**: `dnstest` (24/24), `DnsBridgeProtocolTest`, `NetworkReportTest`, `NetworkSummaryTest`, `ikernel`, Android Java compilation, and NDK arm64 `socktest`/`dnstest` links passed; physical Android execution (`dns.sock` / Private DNS / VPN handover) and `guest/dns/idroid-dns.c` IPv6 guest wiring (needs macOS Xcode SDK) remain **UNTESTED**.

---

### KI-04: Audio `volume_reader` Busy-Loop, `gHaptic` Race, Haptics/Camera/Input Edge Failures (`P1`)
- **Problem description:**
  - iOS `volume_reader()` in `guest/audio/idroid_audio.c:321-358` spins at 100% CPU on `POLLHUP`/`POLLERR`/EOF and can echo stale preferences right after `system_volume_set()`.
  - `gHaptic` is closed/reopened in `haptic_open()` concurrently with lockless RT `write()` in `DoIOOperation()`.
  - `Haptics.java` skips `areEffectsSupported` when `!amplitude`; `RichTapHaptics.java` orphans `tapPlayer` across rapid taps (also see upstream #2181 Android 17 HyperOS 3 `HapticPlayer` crash).
  - `MainActivity.java` drops HID key-ups on focus loss/`onStop()`; `PanelView.java` emits `NaN` on pre-layout `backMove`/`panelY`; `CameraLink.java` permanently disconnects guest camera on `SecurityException` and lacks null check on `display.getMode()`.
  - `idroid-installd.m` skips `'C'` clipboard wakes when `'U'` is read together; `GuestClipboard.java` fails with `ENXIO` if triggered before `idroid-installd` opens `.wake`.
- **Affected source files:** `guest/audio/idroid_audio.c`, `app/src/dev/idroid/panel/{Haptics,RichTapHaptics,MainActivity,PanelView,CameraLink,GuestClipboard}.java`, `guest/installer/idroid-installd.m`.
- **Evidence:** Direct inspection of exact line ranges documented in `AUDIT_REPORT.md` (AUD-07, AUD-08).
- **Reproduction procedure:** Hang up `/dev/idroid-volume`; trigger `backMove` before layout; revoke camera permission and resume `MainActivity`; send `'U'`+`'C'` to `.wake`.
- **Root cause:** Missing `POLLHUP` check in iOS audio loop, missing guards in Java UI/link classes, and `else if` FIFO parsing.
- **Proposed fix:** Patch each site cleanly with unit/regression tests.
- **Regression test:** Java unit tests in `tests/android/`, `scripts/test-audio.sh` (on macOS/device).
- **Priority:** P1 (High).
- **Verification status:** Confirmed in source; fix pending.

---

### KI-05: Missing Capability-Based Compatibility Engine & Windows Host Tooling Gaps (`P1`)
- **Problem description:**
  - `Setup.java` and `Gpu.java` only expose coarse wizard checks and contain a hardcoded SoC string check (`"SM6475"`), with no structured CPU/Kernel/Memory/Graphics/Network capability profile or JSON/Markdown multi-device regression report.
  - POSIX shell scripts and `tools/fwprep` host tests fail under Windows default `core.autocrlf=true` or Windows `syscall.Mmap` assumptions; 4 Java unit tests (`PosterCacheTest`, `IpaPayloadTest`, `BundleAssetsTest`, `IosFileTreeTest`) fail on non-POSIX filesystems.
- **Affected source files:** `app/src/dev/idroid/panel/Setup.java`, `app/src/dev/idroid/panel/Gpu.java`, `tools/fwprep/{cache,image}.go`.
- **Evidence:** Observed directly during baseline build/test verification (`AUDIT_REPORT.md` Section 1) and `Setup.java:46-185`, `Gpu.java:90-94`.
- **Reproduction procedure:** Run `go test ./...` in `tools/fwprep` on Windows; inspect `Setup.java` / `Gpu.java` capability reporting.
- **Root cause:** Capability reporting was built solely for setup UI text; host tools target Linux/macOS.
- **Proposed fix:** Build the `compatibility/` subsystem (Phase One) with structured JSON/Markdown reporting and capability-driven profile evaluation; document host OS constraints clearly.
- **Regression test:** Unit tests for `compatibility/` and CI multi-platform checks.
- **Priority:** P1 (High).
- **Verification status:** Confirmed in source and baseline test run.

---

## Other Tracked Upstream Issues (for Investigation in Phases Two–Six)
- `#2181`: iOS haptics crash on Android 17 (HyperOS 3): NPE in `system_server` `HalVibration.canPipelineWith` via vendor `HapticPlayer` (`RichTapHaptics.java` / `Haptics.java`).
- `#2146`, `#2150`, `#2185`, `#671`: GPU completion-wait overhead / Mali-G615 saturation under load.
- `#2136`: Adreno 730 GPU pipeline failures, camera rendering issues, PosterBoard crashes.
- `#2151`: Dimensity 7300 Ultra / Mali-G615 MC2 boot failure (`"iOS did not start"`).
- `#2075`: QTI SM7750 host exit ~25 s after window shown (`"display link: the host is gone"`).
- `#2193`, `#2073`: Entitlement / Keychain errors (`-25293` / CloudKit entitlement) in third-party IPAs.
- `#193`: Photos draws full-size photo black while thumbnail renders.
- `#2089`, `#2097`, `#2110`, `#2118`, `#2126`, `#2139`, `#2170`, `#2190`: Video playback, PVRTC/DepthStencil, resolution, and third-party app crashes (pending log/device reproduction).
