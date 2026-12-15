<!-- SPDX-License-Identifier: GPL-3.0-or-later -->

# iOS Runtime Next: Repository Audit Report

Baseline commit: `aece28c4397b62867bc1e15aee2493803c16ffad` (`upstream/main`).
Audit date: 2026-12-15.

---

## 1. Baseline Build & Test Status (Verified on Host)

| Check / Target | Environment | Result | Notes |
| --- | --- | --- | --- |
| `ikernel` (`CMake` + `Ninja` + NDK `28.2.13676358`, `arm64-v8a`) | Windows x86_64 | **PASS** | 46/46 targets built cleanly; `build/android/ikernel` linked (`Clang 19.0.1`) |
| `tools/fwprep` Android (`GOOS=android GOARCH=arm64`) | Windows x86_64 + NDK `28.2` | **PASS** | `build/android/fwprep` built cleanly |
| `tools/fwprep/aea` Go tests | Windows x86_64 | **PASS** | `ok idroid/tools/fwprep/aea` |
| `tools/fwprep` host package tests | Windows x86_64 | **FAIL (Host OS)** | `syscall.Mmap` / `syscall.Umask` require POSIX host (Linux/macOS) |
| App resources (`aapt2`), Java (`javac --release 8`), `libidroidpanel.so`, `libidroidrelay.so` | Windows x86_64 + SDK 37.0 + NDK 28.2 | **PASS** | All Java sources and both JNI/relay binaries compiled cleanly |
| `tests/host/` C++ objects (`28` kernel objects) + `vulkanadapttest`, `socktest`, `locktest` | Windows x86_64 + NDK 28.2 | **PASS (Compile)** | Runtime execution requires arm64 Linux or Android device |
| `tests/host/triagelogtest.sh` | WSL2 Ubuntu (`x86_64`) | **PASS** | `triagelogtest: all ok` (after restoring LF line endings) |
| `tests/host/test_*.py` (`unittest`) | WSL2 Ubuntu (`x86_64`) | **PASS** | 15/15 tests passed |
| `scripts/test_*.py` (`unittest`) | WSL2 Ubuntu (`x86_64`) | **PASS** | 34/34 tests passed |
| `tests/android/test_translations.py` & `scripts/check-translations.py` | WSL2 Ubuntu / Windows | **PASS** | 7/7 tests passed; resource counts verified |
| `gpu/perf` `unittest` | WSL2 Ubuntu (`x86_64`) | **PASS** | 12/12 tests passed |
| `tests/host/fdtest.cpp`, `xattrtest.cpp`, `machotest.cpp` | WSL2 Ubuntu (`g++`) | **PASS** | All assertions passed (`all ok`) |
| Java host unit tests (`26` classes in `tests/android/`, `tests/host/`) | Windows x86_64 | **PARTIAL** | 22/26 passed; 4 (`PosterCacheTest`, `IpaPayloadTest`, `BundleAssetsTest`, `IosFileTreeTest`) require POSIX filesystem permissions/symlinks |
| `guest/` (`audio`, `camera`, `dns`, `installer`, `location`, `share`), `tests/guest/`, `tests/abi/`, `gpu/bundle/` | Windows x86_64 | **UNTESTED (SDK)** | Require macOS + Xcode iOS SDK (`27.2`) |
| `tests/guest/`, `tests/abi/`, `tests/host/` arm64 execution, `scripts/test-gpu.sh`, full boot | No attached Android device / arm64 Linux | **UNTESTED (HW)** | Hardware/emulator execution not available in current workspace |

---

## 2. Detailed Source Findings

### Finding AUD-01: MIG Reply Overflow & Stack Over-Read in `mig::Reply` / `ipc::kernel_send`
- **Problem description:** When an in-kernel MIG reply exceeds `cap_` (`4096 + 512`), `mig::Reply::put()` skips writing bytes past `cap_` while still incrementing `size_`, then writes an oversized `msgh_size = size_` into the reply header and passes `size_` to `ipc::kernel_send()` -> `copyin_msg()`. `copyin_msg()` reads `buf + size_` past the end of the stack-allocated `reply[4096 + 512]` buffer, leaking/corrupting stack contents or faulting. Additionally, `Reply::put()` / `put_ndr()` / `finish()` do not reject truncated replies, and `mig.cpp:808-809` reads computed offsets from `rq.data` without bounds checking against `rq.data_size`.
- **Affected source files:** `kernel/mig.cpp`, `kernel/mig_reply.h`, `kernel/ipc.cpp`.
- **Evidence:**
  - `kernel/mig.cpp:152-169`: `if (size_ + n <= cap_) memcpy(out_ + size_, p, n); size_ += n;` followed by `uint32_t h[6] = {bits, size_, ...};` and `return size_;`.
  - `kernel/ipc.cpp:2871-2878`: `uint8_t reply[4096 + 512]; uint32_t rsize = mig::serve(rq, reply, sizeof reply); ... kernel_send(..., reply, rsize, ...)`.
  - `kernel/mig.cpp:808-809`: `out_cap` read via `arg<uint32_t>(rq, 12 + ((in_count + 3) & ~3u))` without validating `in_count` against `rq.data_size`.
- **Reproduction procedure:** Send an in-kernel MIG request whose reply payload exceeds 4608 bytes (or a `MIG_mach_voucher_attr_command` request with `in_count` larger than `rq.data_size`), or call `mach_msg` where `a.local != 0`, `rsize == 0`, and `reply_notifier != 0` (`ipc.cpp:2877-2878`, passing uninitialized `reply` with `size=0` where `end = buf`, `p = buf + 24`, yielding `body_len = 0xffffffe8`).
- **Root cause:** `Reply::size_` tracks desired size rather than clamped/validated written size, and caller checks in `mig::serve` / `ipc::kernel_send` omit bounds validation.
- **Proposed fix:** Track `overflow_` in `mig::Reply` (or clamp `size_` and return an error reply `MIG_ARRAY_TOO_LARGE` / `KERN_RESOURCE_SHORTAGE`), validate `rq.data_size` in `mig.cpp` before `arg<T>`, and guard `rsize > 0 && rsize <= sizeof(reply)` in `ipc.cpp` before `kernel_send`.
- **Regression test:** `tests/host/migtest.cpp` (compiled & executed in WSL2 Ubuntu `x86_64` and compiled for `arm64-v8a` with NDK `28.2`) and `tests/host/msgtest.cpp` (compiled for `arm64-v8a`).
- **Priority:** Critical (P0).
- **Verification status:** **PARTIAL / FIXED IN SOURCE**: `mig::Reply` bounds/fallback verified via `migtest` execution (`migtest: all ok`) and `ikernel` + `msgtest` NDK `28.2` build; arm64 device execution of `msgtest` / `ikernel` remains **UNTESTED (HW)** without an attached Android device.

---

### Finding AUD-02: Mach `copyin_msg` Descriptor OOB Read, Unvalidated Guest OOL Pointers, `dead_urefs` Underflow, and `notifier` Null Dereference
- **Problem description:** Multiple memory-safety and integer bugs in `kernel/ipc.cpp`:
  1. `copyin_msg` advances `p` across `count <= 1024` descriptors before checking `if (p > end)` (`kernel/ipc.cpp:1104-1181`), allowing out-of-bounds reads past `buf + size`.
  2. OOL byte descriptors (`type == 1 || 3`) and OOL port descriptors (`type == 2`) do not validate `vm::range_in_guest(addr, sz)` and allow `sz` up to `UINT32_MAX` into `shm::alloc_raw(sz)` (which calls `fatal("shared arena exhausted")`), and ignore `copyin` failure in `type == 4` and `type == 2`.
  3. `finish_copyout_msg` (`kernel/ipc.cpp:1303-1317`) ignores `vm::map_anon` returning `0` on OOM and writes via `memcpy` to address `0`.
  4. `kernel_send` (`kernel/ipc.cpp:2817-2820`) dereferences `m->descs[0]` even when `m->descs == nullptr` (non-complex message with `notifier != 0`).
  5. `port_mod_refs` (`kernel/ipc.cpp:2455, 2501`) modifies `e->dead_urefs` without checking `delta < 0 && uint32_t(-delta) > e->dead_urefs`, allowing `uint32_t` wrap-around to `0xffffffff`.
- **Affected source files:** `kernel/ipc.cpp`.
- **Evidence:** Direct inspection of `kernel/ipc.cpp:1104-1189, 1303-1317, 2453-2504, 2817-2820`.
- **Reproduction procedure:** Send a complex Mach message with `size = 28` and `count = 10` (reads past `end`), or call `mach_port_mod_refs(task, dead_name, MACH_PORT_RIGHT_DEAD_NAME, -2)` when `dead_urefs == 1`.
- **Root cause:** Missing per-descriptor `p + desc_size <= end` checks, missing `vm::range_in_guest` / OOL cap checks, missing `dead_urefs` underflow guard, and unchecked `m->descs`.
- **Proposed fix:** Validate `p + desc_size <= end` inside the descriptor loop, validate `vm::range_in_guest` and `copyin` results, handle `vm::map_anon == 0` gracefully, guard `m->ndesc > 0 && m->descs` for `notifier`, and add `if (delta < 0 && static_cast<uint32_t>(-delta) > e->dead_urefs) return 18;` in `port_mod_refs`.
- **Regression test:** Extended `tests/host/msgtest.cpp` (truncated complex descriptor, `<24` byte message, `kernel_send` `<24` bytes and non-complex + `reply_notifier`, `port_mod_refs` dead-name underflow/overflow).
- **Priority:** Critical (P0).
- **Verification status:** **PARTIAL / FIXED IN SOURCE**: `ikernel` and `msgtest` compile cleanly with NDK `28.2`; runtime execution of `msgtest` on arm64/Android remains **UNTESTED (HW)** without an attached device.

---

### Finding AUD-03: IOKit `Reader` Unbounded Reads & Unsynchronized `g_ool` Data Race
- **Problem description:** `iokit::Reader` (`kernel/iokit.cpp:1336-1361`) reads `u32`, `u64`, `cstr`, `inband`, and `scalars` without bounds checking against `end_`, whereas `Reader::interest()` (`1363-1377`) does check `end_ - p_`. In addition, `iokit::g_ool` (`kernel/iokit.cpp:1409-1416`) is a process-global unsynchronized `std::vector<uint8_t>` whose `.data()` pointer is returned in `ReplySpec::ool` and copied after `ool_reply()` returns, creating a concurrent UAF/data race across threads issuing IOKit MIG calls.
- **Affected source files:** `kernel/iokit.cpp`.
- **Evidence:** Direct inspection of `kernel/iokit.cpp:1336-1382, 1408-1416`.
- **Reproduction procedure:** Concurrent calls from multiple guest threads to IOKit MIG routines returning OOL buffers (`2805`, `2811`, `2878`, `2888`, `2889`), or malformed IOKit MIG message with truncated body.
- **Root cause:** `Reader` relies on trusted MIG framing and `ool_reply` reuses a single global vector instead of caller-owned/thread-local storage.
- **Proposed fix:** Add explicit bounds checks + `ok()` state to `Reader`, check `r.ok()` at MIG call sites, and make `g_ool` `thread_local` (or store OOL bytes inside a per-call buffer passed into `serve()`).
- **Regression test:** Unit test in `tests/host/iokittest.cpp` validating truncated `Reader` inputs and concurrent `ool_reply` isolation.
- **Priority:** Critical (P0).
- **Verification status:** Verified in source; fix pending.

---

### Finding AUD-04: `DisplayOut::image_available` Holds `lock_` Across Blocking `poll(..., 200)` & `Host::dump` Lock-Order Inversion
- **Problem description:** In `gpu/host/display_out.hpp:217-250`, `image_available()` acquires `lock_` and then executes a blocking `poll(&p, 1, 200)` on PanVK's acquire fence while holding `lock_`, blocking `link_loop()`, `showing()`, `note_presented()`, and `hide()` for up to 200 ms per frame. In `gpu/host/gpu-host.cpp:657-673`, `Host::dump()` (`SIGUSR1` handler) acquires `lock_` and then acquires `present_lock_` (`667`) and `surface_lock_` (`673`), violating the documented lock order (`surface_lock_` before `lock_` at line `3255`, `present_lock_` under no other lock at line `3268`).
- **Affected source files:** `gpu/host/display_out.hpp`, `gpu/host/gpu-host.cpp`.
- **Evidence:** `gpu/host/display_out.hpp:217-250`; `gpu/host/gpu-host.cpp:657-673, 3255, 3268`.
- **Reproduction procedure:** Run on MediaTek/PanVK where an acquire fence stalls `poll(..., 200)` while `DisplayOut::hide()` or `link_loop()` is called; or trigger `SIGUSR1` (`kill -USR1`) while `surface_lock()` / `present()` holds `surface_lock_` or `present_lock_` and attempts to acquire `lock_`.
- **Root cause:** Acquire-fence waiting performed under `DisplayOut::lock_`; `Host::dump()` acquires diagnostic locks in reverse order of runtime paths.
- **Proposed fix:** Snapshot `panvk_` / `source` state, release `lock_` (or acquire fence before locking `lock_` after `AImageReader_acquireNextImageAsync`), and reorder/snapshot in `Host::dump()` to respect `present_lock_` -> `surface_lock_` -> `lock_` (or acquire each independently).
- **Regression test:** Host stress test / `gpu/tests/stress.sh` with concurrent `SIGUSR1` dump and frame presentation.
- **Priority:** High (P1).
- **Verification status:** Verified in source; physical PanVK execution UNTESTED.

---

### Finding AUD-05: GPU Host Surface-Lock Timeout Race, Usage-Flag Mismatch, `g_ram_fd` Stale FD, and `vulkan_adapt.c` Desync/Feature Bugs
- **Problem description:**
  1. `Host::surface_lock` (`gpu/host/gpu-host.cpp:2827-2870`) erases `now.writes` after a 5 s timeout even while command buffers are still writing to the surface, creating a CPU/GPU data race.
  2. `Host::dispatch` (`gpu/host/gpu-host.cpp:1696-1702`) compares `texture.desc.usage == kShaderRead` (`== 1`) rather than `(usage & kShaderRead)` and skips `kRgfxAccelMethodSubmitBatch`, missing synchronization for textures with combined flags (e.g., `ShaderRead | PixelFormatView`).
  3. `kernel/gpu.cpp:945-970`: `surface_ram()` caches `g_ram_fd` (received via `SCM_RIGHTS` without duping `>= fileport::kPrivate`), sets `g_ram_fd = -2` permanently on transient failure, and neither `gpu::reset()` nor `gpu::reset_after_fork()` closes/resets `g_ram_fd` (while `proc.cpp:1114-1120` closes `< 1024` on `POSIX_SPAWN_CLOEXEC_DEFAULT`).
  4. `gpu/host/vulkan_adapt.c:1012-1029`: `CmdBeginRendering` leaves `c->rendering = 0` on `CreateFramebuffer` failure, then `CmdEndRendering` unconditionally calls `CmdEndRenderPass2`. Also `variant()` (`1347`) passes `VK_NULL_HANDLE` instead of `VkPipelineCache`, `GetPhysicalDeviceFeatures2` (`2276, 2281`) unconditionally reports `shaderTerminateInvocation` and `shaderZeroInitializeWorkgroupMemory`, and `rewrite_spirv` (`1698`) skips `OpTerminateInvocation` lowering for SPIR-V ≤ 1.4.
- **Affected source files:** `gpu/host/gpu-host.cpp`, `kernel/gpu.cpp`, `gpu/host/vulkan_adapt.c`.
- **Evidence:** Direct inspection of the cited line ranges in all three files.
- **Reproduction procedure:** Submit a `SubmitBatch` sampling an IOSurface texture with `MTLTextureUsageShaderRead | MTLTextureUsagePixelFormatView`; spawn a child process with `POSIX_SPAWN_CLOEXEC_DEFAULT` using `IOSurface` + GPU; run Vulkan 1.1/1.2 device lacking `zeroInitializeWorkgroupMemory`.
- **Root cause:** Exact equality check on bitmask, un-duped/un-reset global `g_ram_fd`, unguarded `CmdEndRendering` and hardcoded feature flags in `vulkan_adapt.c`.
- **Proposed fix:** Use bitmask check `& kShaderRead` across both `Submit` and `SubmitBatch`; dup `g_ram_fd` above `fileport::kPrivate` and reset on `gpu::reset()`/`reset_after_fork()`; track `c->rendering` in `CmdEndRendering` and query actual extension features in `vulkan_adapt.c`.
- **Regression test:** Extend `tests/host/vulkanadapttest.c` and `gpu/tests/regress.sh`.
- **Priority:** High (P1).
- **Verification status:** Verified in source; GPU execution UNTESTED.

---

### Finding AUD-06: Networking & DNS Gaps (IPv6/AAAA, Private DNS Fallback, `lo_route` External-Send Breakage, DNS `skip_name` Validation)
- **Problem description:**
  1. `guest/dns/idroid-dns.c:103, 168` and `kernel/bsd_net.cpp:2360` only resolve IPv4 (`AF_INET` / `A` records), unconditionally returning empty `AAAA` records (`-65554` / 0 answers), while `kernel/bsd_if.cpp` and `NetworkLink.java` only expose IPv4 routes/addresses (`HAS_IPV4` in `necp_result`).
  2. On Android devices where `/dev/socket/dnsproxyd` is unreachable and Private DNS is active (`NetworkLink.java:107-118` writes empty `network-dns`), `resolve4_linux_dns` (`kernel/bsd_net.cpp:2018-2036`) finds 0 nameservers and fails all resolution.
  3. `lo_route` (`kernel/bsd_net.cpp:906-944`) permanently replaces a UDP socket with an `AF_UNIX` socket when sending to `127.0.0.1:<1024>`; any subsequent send from that socket to a non-loopback address returns `ENETUNREACH` (`916`), and `::1:<1024>` is not intercepted.
  4. `resolve4_linux_dns` (`kernel/bsd_net.cpp:2063-2071`) `skip_name` treats reserved label types `(b & 0xc0) == 0x40 || 0x80` as length `1 + b` rather than rejecting malformed DNS responses.
- **Affected source files:** `kernel/bsd_net.cpp`, `kernel/bsd_if.cpp`, `guest/dns/idroid-dns.c`, `app/src/dev/idroid/panel/NetworkLink.java`.
- **Evidence:** Direct inspection of `kernel/bsd_net.cpp:906-944, 2018-2071, 2340-2389`, `guest/dns/idroid-dns.c:103, 168`, `NetworkLink.java:107-131`.
- **Reproduction procedure:** Send a malformed DNS response with `(b & 0xc0) == 0x40` to `resolve4_linux_dns`; reuse an unbound UDP socket to send to `127.0.0.1:53` then `8.8.8.8:53`; test IPv6-only lookup (`AF_INET6`) in `dnslookup` / `network`.
- **Root cause:** IPv4-only architecture in `resolve4`/`idroid-dns`/`network-v4`, in-place `dup3` socket replacement in `lo_convert`, and missing label-type mask check in `skip_name`.
- **Proposed fix:** Android `DnsLink` (`dns.sock`) active-network resolver (bypassing `dnsproxyd` SELinux blocks, obeying Private DNS and VPN routing), `net.idroid.resolve6`, multiplexed hedged UDP DNS + fixed `skip_name`, bounded TTL `DnsCache` + `NetIfCache`, `sendmmsg`/`recvmmsg` batching, and `NetworkLink`/`WifiLink` deduplication.
- **Regression test:** `tests/host/dnstest.cpp`, `tests/host/socktest.cpp`, `tests/android/DnsBridgeProtocolTest.java`, `tests/guest/network.c`, `tests/guest/dnslookup.c`.
- **Priority:** High (P1).
- **Verification status:** **PARTIAL / ANDROID & KERNEL FIXES VERIFIED ON HOST**: `dnstest` (`24/24`), `DnsBridgeProtocolTest`, `ikernel`, Android Java compilation, and NDK arm64 `socktest`/`dnstest` links passed; physical Android execution (`dns.sock`/Private DNS/VPN) and `guest/dns/idroid-dns.c` IPv6 guest wiring (macOS Xcode SDK) remain **UNTESTED**.

---

### Finding AUD-07: iOS Audio `volume_reader` 100% CPU Busy-Loop on Hangup & `gHaptic` FD-Reuse Race
- **Problem description:**
  1. In `guest/audio/idroid_audio.c:321-358`, the iOS `volume_reader()` thread polls `/dev/idroid-volume` without checking `p.revents & (POLLHUP | POLLERR | POLLNVAL)` (unlike the macOS `volume_reader()` at line `236`), and ignores `n == 0` EOF. When the device hangs up or closes, `poll()` returns immediately forever, spinning the thread at 100% CPU while invoking `CFPreferencesCopyAppValue` (`system_volume()`). Additionally, calling `system_volume()` immediately after async `system_volume_set(v)` (`342-356`) can echo a stale preference value back to Android.
  2. `guest/audio/idroid_audio.c:88-89, 305-309, 987-989`: `haptic_open()` closes `gHaptic` before setting `gHapticGone`, racing locklessly with real-time `DoIOOperation()` `write(gHaptic, ...)`.
- **Affected source files:** `guest/audio/idroid_audio.c`.
- **Evidence:** Direct inspection of `guest/audio/idroid_audio.c:236` vs `321-358`, and `305-309, 987-989`.
- **Reproduction procedure:** Close the host end of `/dev/idroid-volume` (`volume.sock`) while `audiomxd` has `iDroidAudio` loaded; observe `volume_reader` thread CPU usage.
- **Root cause:** Missing `POLLHUP | POLLERR | POLLNVAL` / EOF break in iOS `volume_reader()` (already fixed in macOS variant at line 236) and unsynchronized `gHaptic` fd swap.
- **Proposed fix:** Add `POLLHUP | POLLERR | POLLNVAL` and `n == 0` exit handling to iOS `volume_reader()`, debounce `system_volume()` readback after `system_volume_set()`, and guard `gHaptic` lifecycle properly.
- **Regression test:** Host/guest audio test (`scripts/test-audio.sh`).
- **Priority:** High (P1).
- **Verification status:** Verified in source; fix pending (macOS Xcode required to compile `guest/audio/`).

---

### Finding AUD-08: Android App Input, Haptics, Camera, Clipboard, and `Guest`/`Installer` Races
- **Problem description:**
  1. `Haptics.java:56-57, 92-98`: When `!amplitude`, `tapSupport` is `null` and `tap()` unconditionally calls `createPredefined()`, skipping the `createOneShot` fallback even if the device does not support predefined effects.
  2. `RichTapHaptics.java:79-82`: `tap()` overwrites `tapPlayer` without calling `stopTap()` on prior players, and `sustainEnd()` does not clear `tapPlayer` (also relevant to upstream #2181 vendor `HapticPlayer` instability).
  3. `MainActivity.java:732-763, 1031-1035`: `onWindowFocusChanged(false)` and `onStop()` clear `iosVolUp`/`iosVolDown`/`chord` state without releasing held HID keys over `PanelLink`.
  4. `PanelView.java:1716-1725, 1801-1805`: `backMove()` and `panelY()` divide by `screen.width()` / `screen.height()` without guarding `> 0`, emitting `NaN` coordinates on pre-layout back gestures.
  5. `CameraLink.java:234-241, 254-256`: `open()` permanently disconnects the non-reconnecting guest camera socket on transient `SecurityException`, and `previewSize()` dereferences `display.getMode()` without null-checking.
  6. `guest/installer/idroid-installd.m:764-771`: `else if (memchr(buf, 'C', n))` drops clipboard `'C'` notifications when `'U'` arrives in the same FIFO read; `GuestClipboard.java:75-82, 130` immediately fails with `ENXIO` if invoked before `idroid-installd` opens `.wake`.
  7. `DownloadService.java:93-101, 211-212`: `PAUSE` action uses `PendingIntent.getService` instead of `getForegroundService`; `SetupActivity.java:727-750` mixes stale static `FirmwareDownload.status` across `Device.select()` changes.
- **Affected source files:** `Haptics.java`, `RichTapHaptics.java`, `MainActivity.java`, `PanelView.java`, `CameraLink.java`, `GuestClipboard.java`, `DownloadService.java`, `SetupActivity.java`, `guest/installer/idroid-installd.m`.
- **Evidence:** Direct inspection of the cited line ranges in all listed files.
- **Reproduction procedure:** Trigger `PanelView.backMove()` before `layoutScreen()` sets non-empty `screen` (`0x0`), or call `Haptics` on `!amplitude` / `RichTapHaptics` rapid taps, or trigger `GuestClipboard.copy(a, false)` while booting.
- **Root cause:** Missing pre-layout `screen.width() > 0 && screen.height() > 0` guards, missing HID key-up flush on focus loss/stop, missing `stopTap()` in `RichTapHaptics`, `else if` FIFO dispatch, and un-scoped static download status.
- **Proposed fix:** Guard `screen.width() > 0 && screen.height() > 0` in `PanelView`, call `stopTap()` in `RichTapHaptics`, release held HID keys before disconnecting, guard `display.getMode()`, handle `SecurityException` gracefully in `CameraLink`, and replace `else if` with `if` in `idroid-installd.m`.
- **Regression test:** Java unit tests in `tests/android/` (`PanelView` geometry / `Haptics` / `Setup` / `Network` tests).
- **Priority:** High (P1).
- **Verification status:** Verified in source; fix pending.

---

### Finding AUD-09: Incomplete Thread/Signal/Filesystem Semantics & Unchecked Guest Pointers in `kernel/`
- **Problem description:**
  1. Unvalidated guest pointers (`gp<T>` / `memcpy` without `vm::range_in_guest` or `copy_in`/`copy_out`) in `kernel/mach.cpp`, `kernel/bsd_fs.cpp`, `kernel/bsd.cpp`, `kernel/proc.cpp`, and `kernel/iosurface.cpp:1138`.
  2. `threads::kill_others()` (`kernel/threads.cpp:456-458`) is a log-only stub during multithreaded `execve` (`kernel/proc.cpp:1230`).
  3. `M_task_for_pid` / `M_task_name_for_pid` (`kernel/mach.cpp:298-313`) perform no uid/entitlement checks.
  4. `proc::wait4` (`kernel/proc.cpp:1742-1750`) ignores `gpid == 0` / `gpid < -1` process groups and strips `WCONTINUED`.
  5. `posix_spawn` `CLOEXEC_DEFAULT` (`kernel/proc.cpp:1051, 1114-1120`) scans only FDs `< 1024`.
  6. `B_sem_open` (`kernel/bsd_fs.cpp:1484-1495`) uses PID-only temp filename (`%s.%d`), racing concurrent threads.
  7. `iosurface::drop_global` (`kernel/iosurface.cpp:555-559`) leaks surface slot + RAM span forever if `gpu::surface_gone` fails; `iosurface::method` (`992-1086`) holds shared `g->lock` during disk I/O.
  8. `FSEVENTS_CLONE` (`kernel/bsd.cpp:1808-1816`) leaks pipe write FDs after 8 calls; `iokit.cpp:3423-3428` leaks connection slot on rejected `IOHIDEventService` open; `threads.cpp:299-310` leaks `Start` on thread creation error; `signals.cpp:816-828` leaks `ThreadHost` stack if `g_retired` is full.
- **Affected source files:** `kernel/mach.cpp`, `kernel/bsd_fs.cpp`, `kernel/bsd.cpp`, `kernel/proc.cpp`, `kernel/threads.cpp`, `kernel/iosurface.cpp`, `kernel/iokit.cpp`, `kernel/signals.cpp`.
- **Evidence:** Direct inspection and `Kernel Subsystem Auditor` report against the exact line numbers cited above.
- **Reproduction procedure:** Pass unmapped/host address to `bsd_fs` `statfs64`/`getxattr`/`getattrlist` or `mach.cpp` traps; run `sem_open` concurrently across two threads; exceed 8 `FSEVENTS_CLONE` ioctls; call `waitpid(0, ...)` for process group reaping.
- **Root cause:** Incremental bring-up assumptions (1024 fd limit, missing `range_in_guest` wrappers, incomplete `execve` thread teardown).
- **Proposed fix:** Systematically replace raw `gp<T>` dereferences with `copy_in`/`copy_out`/`range_in_guest`, fix `B_sem_open` temp naming (include TID / `mkstemp`), fix `wait4` pgid handling, close leaked FDs/slots on error paths.
- **Regression test:** `tests/host/` and `tests/abi/` tests.
- **Priority:** Medium-High (P1/P2).
- **Verification status:** Verified in source; fixes queued.

---

### Finding AUD-10: Coarse Device Compatibility Checks & SoC-Name Branching
- **Problem description:** `Setup.java` only reports binary checks for `atomics`, `paca`, `PR_PAC_SET_ENABLED_KEYS` / kernel release, `totalMem`, and `freeStorage`, while `Gpu.java:90-94` still branches on `Build.SOC_MODEL` (`"SM6475"`), and neither produces a structured capability-based compatibility report (CPU features, memory pressure/available RAM, kernel capabilities, Vulkan API/driver/extensions/features/workgroup limits) for multi-device regression tracking.
- **Affected source files:** `app/src/dev/idroid/panel/Setup.java`, `app/src/dev/idroid/panel/Gpu.java`, `kernel/cpu_topo.h`.
- **Evidence:** `Setup.java:46-185`, `Gpu.java:90-94, 242-269`.
- **Reproduction procedure:** Run `SetupActivity` on devices with varying RAM pressure, partial Vulkan 1.1/1.2/1.3 feature sets, or unsupported CPU features; inspect lack of structured JSON/Markdown capability report.
- **Root cause:** Compatibility checks were designed solely for interactive setup wizard rows.
- **Proposed fix:** Implement the `compatibility/` capability detection engine (CPU, kernel, memory, graphics, network, profiles, diagnostics) producing machine-readable JSON and human-readable Markdown reports grounded in probed hardware/driver capabilities.
- **Regression test:** Host/unit tests verifying capability classification, report schema, and `UNTESTED` preservation.
- **Priority:** High (P1, Phase One deliverable).
- **Verification status:** Verified in source; implementation planned in Phase One.
