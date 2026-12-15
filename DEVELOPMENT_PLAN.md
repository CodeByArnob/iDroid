<!-- SPDX-License-Identifier: GPL-3.0-or-later -->

# iOS Runtime Next: Engineering Development Plan

Baseline commit: `aece28c4397b62867bc1e15aee2493803c16ffad` (`upstream/main`).
Development branch: `dev/ios-runtime-next` (`main` tracks `upstream/main` cleanly).

---

## Phase Zero: Repository Discovery & Baseline (Current Phase)
- [x] Clone fork (`CodeByArnob/iDroid`), configure clean `upstream` (`tiann/iDroid`), create `dev/ios-runtime-next`.
- [x] Establish baseline build (`ikernel`, `fwprep` Android, app Java/JNI/relay, host test objects) and run all host-executable tests (WSL2 Ubuntu + Windows SDK/NDK).
- [x] Inspect `kernel/`, `gpu/`, `app/`, `guest/`, `tools/fwprep/`, `tests/`, `scripts/`, `.github/workflows/`.
- [x] Deliver `AUDIT_REPORT.md`, `SOURCE_MAP.md`, `KNOWN_ISSUES.md`, `DEVICE_COMPATIBILITY.md`, `DEVELOPMENT_PLAN.md`.
- [x] **First Fix (Task F):** Fix P0 `mig::Reply` overflow / `MIG_mach_voucher_attr_command` OOB read (`kernel/mig_reply.h`, `kernel/mig.cpp`) and `ipc::copyin_msg` / `finish_copyout_msg` / `port_mod_refs` / `kernel_send` safety bugs (`kernel/ipc.cpp`), add `tests/host/migtest.cpp` + `tests/host/msgtest.cpp` regression tests, verify `migtest` execution + `ikernel`/`msgtest` NDK build (arm64 runtime execution remains `UNTESTED` without device; `iokit.cpp` `AUD-03` queued next in Phase Two).

## Phase One: Device Compatibility Engine (`compatibility/`)
- Build modular capability detection across native C++20/C and Java (`compatibility/device`, `cpu`, `kernel`, `memory`, `graphics`, `network`, `profiles`, `diagnostics`).
- Probe capabilities rather than matching device model names:
  - CPU: ARM64 ABI, LSE `atomics`, `lrcpc`, `jscvt`, `paca`/`pacg`, `sha3`, big.LITTLE `cpufreq` policies.
  - Kernel: `uname` version, `PR_PAC_SET_ENABLED_KEYS`, `MAP_FIXED_NOREPLACE`, `pidfd_getfd`, `seccomp`, phantom-process monitor state.
  - Memory/Storage: physical RAM, available RAM / pressure (`MemAvailable`), free storage vs firmware requirement.
  - Graphics: Vulkan instance/physical device enumeration, vendor/device ID, driver ID/version, API version, floor & optional extensions/features, workgroup limits, eligibility (`FULL`, `SMALL_FLOOR`, `ADAPTED`, `SERVICES_ONLY`, `CPU_ONLY`).
- Emit structured JSON + Markdown compatibility reports and integrate unit tests.

## Phase Two: Kernel Compatibility Hardening (`kernel/`)
- Resolve P0/P1 findings in `mig.cpp`, `ipc.cpp`, `iokit.cpp`, `iosurface.cpp`, `gpu.cpp`, `proc.cpp`, `bsd_fs.cpp`, `bsd_lock.cpp`, `signals.cpp`, `threads.cpp`:
  - Complete guest pointer validation (`vm::range_in_guest`, `copy_in`/`copy_out`) in `mach.cpp`, `bsd_fs.cpp`, `bsd.cpp`, `proc.cpp`, `iosurface.cpp`.
  - Fix `gpu::surface_ram()` FD lifecycle (`fileport::kPrivate` dup + `reset_after_fork`), `iosurface::drop_global` slot leak, `FSEVENTS_CLONE` FD leak, `B_sem_open` temp-file race, `proc::wait4` pgid handling, `CLOEXEC_DEFAULT` `> 1024` fd scan.
  - Preserve ABI parity (`tests/abi/expected/` + `deviations.txt`).

## Phase Three: Network Reliability & Optimization (`kernel/bsd_net.cpp`, `kernel/bsd_if.cpp`, `guest/dns/`, `NetworkLink.java`, `DnsLink.java`)
- [x] Fix `DnsLink` (`dns.sock`) active-network bridge so Android DNS, Private DNS (DoT/DoH), and VPN routing work even when `/dev/socket/dnsproxyd` is SELinux-restricted, with bounded L1 caching (`DnsBridgeProtocol.java`).
- [x] Harden `kernel/dns_helpers.h` (`skip_name` reserved label checks, IPv6 `AAAA` `net.idroid.resolve6`), multiplexed non-blocking `resolve_linux_dns` with 200ms hedging, literal IP zero-syscall path, bounded `DnsCache` with epoch invalidation, `NetIfCache` (`bsd_if.cpp`), and `sendmmsg`/`recvmmsg` batching (`bsd_net.cpp`).
- [x] Add `onAvailable`/`onCapabilitiesChanged` handling + route/DNS/Wi-Fi deduplication in `NetworkLink.java` and `WifiLink.java`, plus unit/host tests (`dnstest.cpp`, `socktest.cpp`, `DnsBridgeProtocolTest.java`).
- [ ] Wire `net.idroid.resolve6` + IPv6 `necp_result` / guest tests (`tests/guest/network.c`, `tests/guest/dnslookup.c`, `guest/dns/idroid-dns.c`) via macOS Xcode CI runner and physical device Wi-Fi <-> cellular <-> VPN tests.

## Phase Four: Graphics Compatibility (`gpu/`, `kernel/gpu.cpp`)
- Fix `DisplayOut::image_available` blocking `poll()` under `lock_` (`display_out.hpp`), `Host::dump` lock-order inversion, `Host::surface_lock` timeout race, and `SubmitBatch` / masked `kShaderRead` sync (`gpu-host.cpp`).
- Fix `vulkan_adapt.c` (`CmdBeginRendering`/`CmdEndRendering` failure handling, `VkPipelineCache` for dynamic-state pipelines, driver-queried feature flags, `OpTerminateInvocation` lowering for SPIR-V <= 1.4, resource cleanup).
- Investigate #671 completion-wait latency and Mali/Adreno/PowerVR workarounds once `work/src/{reims-vgpu,metal2vulkan}` and hardware test devices are available.

## Phase Five & Six: Android Integration (`app/`) & Guest Services (`guest/`)
- Fix `Haptics.java` `!amplitude` fallback, `RichTapHaptics.java` `tapPlayer` lifecycle (#2181), `MainActivity.java` held-key release on focus loss/`onStop()`, `PanelView.java` pre-layout `NaN` guard, `CameraLink.java` transient `SecurityException` + null `Display.Mode`, `DownloadService.java` foreground `PendingIntent`, `SetupActivity.java` per-device download status.
- Fix `guest/audio/idroid_audio.c` iOS `volume_reader` `POLLHUP`/EOF busy-loop and `gHaptic` lockless fd race, and `guest/installer/idroid-installd.m` `.wake` `'U'`+`'C'` read + `runOrientationHelper` reap on error.
- Coordinate macOS Xcode CI runner validation for `guest/`.

## Phase Seven: Performance Engineering, Multi-Device Regression Suite & CI
- Add structured multi-device regression runner (`JSON` + `Markdown` outputs across all 13 categories with strict `PASS`/`FAIL`/`UNTESTED`/`UNSUPPORTED`/`PARTIAL` semantics).
- Add GitHub Actions CI checks for static analysis, host C++ tests, Go tests, Java unit tests, APK build, and macOS guest build.
- Benchmark boot time, RAM, CPU/GPU utilization, frame latency, and IPC overhead before/after optimizations.
