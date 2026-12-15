<!-- SPDX-License-Identifier: GPL-3.0-or-later -->

# iOS Runtime Next: Source Map

Baseline commit: `aece28c4397b62867bc1e15aee2493803c16ffad` (`upstream/main` / `origin/main`).

## Top-Level Repository Layout

| Path | Language / Stack | Role |
| --- | --- | --- |
| `kernel/` | C++20, arm64 ASM (`entry.S`) | `ikernel` static arm64 binary standing in for XNU (`seccomp` trap dispatch, BSD, Mach IPC/MIG, VM, IOKit, IOSurface, host links) |
| `kernel/gen/` | Generated C++ tables | Trap and MIG routine name tables generated from XNU (`tools/gen_*_names.py`) |
| `app/` | Java 8+, Android JNI C (`display.c`), XML | Android host app (`dev.idroid.panel`), built without Gradle via `scripts/build-apk.sh` |
| `gpu/` | C++ / C / Rust patches / ObjC stubs | `gpu-host`, `vulkan_shim.c` (`libidroid_vulkan.so`), `vulkan_adapt.c`, patch series for `reims-vgpu`/`metal2vulkan`/`mesa`, Metal bundle compat stubs, device records, perf/tests |
| `guest/` | C / Objective-C (arm64e, iOS SDK) | Code running inside iOS/macOS (`audio/`, `camera/`, `clipboard/`, `dns/`, `installer/`, `location/`, `maps/`, `panel/`, `share/`) |
| `tools/fwprep/` | Go + cgo (LZFSE, zlib) | Firmware preparation (`libfwprep.so` + host `fwprep`): IPSW/AEA/APFS unpacking, dyld shared cache rebasing/patching, IOKit registry, Data volume, launchd job cache |
| `tools/` | Python, C | `panel.py`, `display-relay.c` (`libidroidrelay.so`), `gen_logo.py`, `gen_mig_names.py`, `gen_trap_names.py` |
| `scripts/` | POSIX sh, Python | Build, deploy, boot, test, and symbolication scripts (`device.sh` selects `shell`, `app`, or `local`) |
| `tests/` | C, C++20, ObjC, Java, Python, sh | `tests/guest/` (arm64e guest self-tests), `tests/abi/` (XNU parity tests + `expected/` + `deviations.txt`), `tests/host/` (host-side unit/kernel tests), `tests/android/` (app Java/translation tests) |
| `docs/` | Markdown | Developer docs (`architecture.md`, `building.md`, `development.md`, `settings-and-translations.md`, `gpu/*.md`) |
| `fw/` | Python | Firmware analysis (`isa_census.py`) |
| `spikes/` | C / scripts | Host capability probes (`p0probe.c`) and Camera2 / AVPlayer experiments |
| `site/` | Web | Project website (`idroid.run`) |
| `.github/` | YAML, CJS | CI workflows (`test.yml`, `apk.yml`, `gpu-patches.yml`, `docker.yml`, `pr-hygiene.yml`, `pr-review.yml`, `issues.yml`, `site.yml`, `cache-prune.yml`) |

---

## `kernel/` Module Breakdown (`CMakeLists.txt`)

| File | Responsibility |
| --- | --- |
| `kernel/main.cpp` | CLI flag parsing (`--root`, `--log`, `--gpu`, `--panel-socket`, `--refresh`, etc.), initialization, `seccomp` setup, initial `launchd` load |
| `kernel/entry.S`, `kernel/trap.cpp` | Guest `svc #0x80` trap entry/exit, `call()`, `dispatch()`, `guest_crashed()`, `EINTR_` restart capture |
| `kernel/signals.cpp` | Host signal handlers, 256 KiB aligned `ThreadHost` altstacks, Mach thread suspend/resume/state, Darwin sigframes & `guest_sigreturn`, probes/pokes, `install_seccomp` |
| `kernel/bsd.cpp` | Primary BSD syscall dispatcher (`bsd()`), `/dev/disk*`, bridge device opens, `do_mmap`, `do_fcntl`, termios, `psynch_*`, `ulock`, `B_ioctl`, `B___mac_syscall` |
| `kernel/bsd_fd.cpp` | `getdirentries64` translation from Linux `getdents64` |
| `kernel/bsd_fs.cpp` | Filesystem syscalls (`statfs64`, `clone_tree`, `getattrlist*`, `setattrlist*`, inode-to-path cache, `poll`/`select`/`pselect`, `shm_*`/`sem_*`, xattrs) |
| `kernel/bsd_lock.cpp` | `do_fcntl_lock` Darwin `flock` to Linux `flock64` / `F_OFD_*` translation |
| `kernel/bsd_net.cpp`, `kernel/dns_helpers.h` | BSD sockets, RFC 1035 parser/cache, Android `dns.sock` bridge + `/dev/socket/dnsproxyd` + multiplexed UDP fallback (`resolve4`/`resolve6`), private privileged loopback UDP (`lo_route`/`lo_convert`), `PF_SYSTEM` `ntstat`, `NECP`, `connectx`, `sendmsg_x`/`recvmsg_x` (`sendmmsg`/`recvmmsg` fast path) |
| `kernel/bsd_if.cpp` | `en0` / `lo0` interface enumeration (`NET_RT_IFLIST*`, `NET_RT_DUMP*`, `IFMIB`), `SIOCGIF*` ioctls, `SIOCGCONNINFO64`, `network-v4` / netlink route lookups |
| `kernel/bsd_proc.cpp` | `proc_info` / `proc_info_extended_id` (`LISTPIDS`, `PIDINFO`, `PIDFDINFO`, `PIDRUSAGE`, `SET_DYLD_IMAGES`) |
| `kernel/bsd_sysctl.cpp` | `sysctl` / `sysctlbyname` tables, `copy_in`/`copy_out`, `KERN_PROC_PID`, `KERN_PROCARGS2`, `net.idroid.{resolve4,location,motion}` |
| `kernel/bsd_aio.cpp`, `kernel/bsd_misc.cpp` | Async I/O and miscellaneous BSD syscalls |
| `kernel/mach.cpp` | Mach trap dispatcher (`mach()`), `mach_msg2`, port traps, `mach_vm_*`, `task_for_pid`, `host_create_mach_voucher_trap` |
| `kernel/mig.cpp`, `kernel/mig_reply.h` | In-kernel MIG server (`Reply`, `parse()`, `serve()`) for `kHost`, `kTask`, `kThread`, `kMemEntry`, `kVoucher`, `kSemaphore`, `kEventlink`, etc. |
| `kernel/ipc.cpp` | Shared-memory Mach IPC (`Ipc`, `Port`, `Entry`, `Task`), port sets, notifications, OOL/port copyin/copyout, semaphores, eventlinks, `mk_timer_*` |
| `kernel/fileport.cpp` | Cross-process Mach `fileport` backing via 8 inherited `SOCK_SEQPACKET` queues + `pidfd_getfd` / SCM_RIGHTS relay |
| `kernel/vm.cpp` | Guest VA bitmap allocator (`g_bits`), `allocate`/`release`/`map_anon`/`protect`, `make_shareable`, deferred reclamation ring |
| `kernel/memobj.cpp` | Mach memory entries (`mem-*`), `LocalMap`/`RemoteMap` CoW & remapping, `/proc/self/maps` cache, write-fault handling |
| `kernel/shm.cpp` | 8 GiB `memfd_create` shared arena allocator (`MADV_REMOVE`), cross-process futex `Lock` with dead-owner recovery, exit quiescence |
| `kernel/proc.cpp` | Shared `Proc` table, `posix_spawn`, `fork`, `execve`, `memorystatus_level`, credentials/personas/containers, `wait4`, `kill` |
| `kernel/threads.cpp` | `bsdthread_create`/`terminate`, QoS-to-nice mapping, libdispatch workqueue/workloop worker management |
| `kernel/kevent.cpp` | `kqueue`/`kevent` & Mach workloops (`epoll_main`, `watch_edge`, filter collection) |
| `kernel/iokit.cpp` | IORegistry (`registry.bin`), OSSerializeBinary/XML, virtual services, framebuffer `FrontBuffer`, HID/touch/motion delivery, MIG `2800..2890` |
| `kernel/iosurface.cpp` | Shared `IOSurface` table (`kMaxSurfaces=4096`), OSSerializeBinary KV persistence, backing RAM mapping, layout/stride, GPU residency |
| `kernel/gpu.cpp` | GPU `.igdv` adoption, `gpulink` Unix socket pool, `host_method`, shared-event/display/surface-RAM host RPCs |
| `kernel/hostlink.cpp`, `battery.cpp`, `sensors.cpp`, `torch.cpp`, `wifi.cpp`, `avc.cpp`, `scaler.cpp`, `commpage.cpp`, `counter.cpp`, `cpu_topo.h`, `cred.cpp`, `darwin.cpp`, `identity.cpp`, `isa_compat.cpp`, `codesign.cpp`, `loader.cpp`, `log.cpp`, `path.cpp`, `sem.cpp` | Host device links, video decoder bridge, commpage/timebase, CPU topology detection, credentials/codesign stubs, Mach-O/dyld loader, path translation |

---

## `gpu/` Module Breakdown

| Path | Role |
| --- | --- |
| `gpu/sources.lock` | Pinned upstream commits for `reims-vgpu`, `metal2vulkan`, `libadrenotools`, `mesa` |
| `gpu/host/gpu-host.cpp` | `gpu-host` server hosting `libreims_vgpu.so` (control ring, region blocks, queues, shared events, cached `SurfaceBlock`s) |
| `gpu/host/display_out.hpp` | `AImageReader` + `ANativeWindow` + SCM_RIGHTS frame relay to `libidroidpanel.so` |
| `gpu/host/vulkan_shim.c`, `vulkan_shim.map` | `libidroid_vulkan.so` custom Vulkan loader via `libadrenotools` + PanVK identity check |
| `gpu/host/vulkan_adapt.c`, `vulkan_adapt.h`, `vulkan_adapt_fns.inc` | Vulkan 1.3-over-1.1/1.2 adapter (`synchronization2`, `dynamicRendering`, extended dynamic state, SPIR-V lowering) |
| `gpu/host/gpu_perf.hpp`, `frame_hint.hpp`, `peer_watch.hpp` | Big.LITTLE frame-thread pinning, ADPF `APerformanceHint` session, epoll peer disconnect watcher |
| `gpu/patches/metal2vulkan/` | 47 patches against `metal2vulkan` (driver workarounds, floor relaxations, `SYNC_FD`, pipeline cache checkpoints, memoryless stores) |
| `gpu/patches/reims-vgpu/` | 37 patches + `prepare.sh` (`android-as-linux.py`) for Android port, `ANativeWindow`, PVRTC, coherence tracking |
| `gpu/patches/mesa/` | 1 patch (`u_gralloc` fallback modifier query for Turnip) |
| `gpu/bundle/compat/` | iOS/watchOS build compatibility headers and `IOGPU.framework/IOGPU.tbd` stub |
| `gpu/record/` | `record-device.c` and `adreno840.igdv` |
| `gpu/tests/`, `gpu/perf/` | On-device GPU regression scripts and SurfaceFlinger latency/gap analyzers |

---

## `app/` Module Breakdown (`app/src/dev/idroid/panel/` + `app/jni/`)

| Group | Key Files |
| --- | --- |
| **Core & Lifecycle** | `MainActivity.java`, `BackgroundService.java`, `Kernel.java`, `Device.java`, `BootStats.java`, `BootDiagnostics.java`, `BootHelp.java`, `ExitReport.java`, `ExitSummary.java`, `AppCrashes.java` |
| **Setup & Firmware** | `SetupActivity.java`, `Setup.java`, `DownloadService.java`, `FirmwareDownload.java`, `FirmwareRange.java`, `FirmwareChunkLog.java`, `FirmwareStaging.java`, `FirmwareInstall.java`, `GuestFiles.java`, `BundleAssets.java`, `Locales.java`, `PosterCache.java`, `PhoneDisplay.java` |
| **Display & Input** | `PanelView.java`, `PanelLink.java`, `PanelOutbox.java`, `DisplayLink.java`, `app/jni/display.c`, `ScrollPacing.java`, `BootAnimation.java`, `ImmersiveMode.java`, `WindowBrightness.java`, `WatchCase.java`, `OrientationLockSync.java`, `OrientationLockSyncState.java`, `MacControls.java`, `MacKeyMap.java`, `MacDesktop.java`, `MacDesktopPrefs.java`, `MacExternalDisplay.java`, `ExternalTrackpad.java` |
| **Audio, Haptics, Media** | `AudioLink.java`, `MicLink.java`, `VolumeLink.java`, `HapticLink.java`, `HapticDetector.java`, `Haptics.java`, `LinearMotorHaptics.java`, `RichTapHaptics.java`, `CameraLink.java`, `CameraYuv.java`, `TorchLink.java`, `TorchLinkState.java`, `VideoDecoderLink.java`, `AvcProtocol.java` |
| **GPU & Network** | `Gpu.java`, `NetworkLink.java`, `DnsLink.java`, `DnsBridgeProtocol.java`, `NetworkCheck.java`, `NetworkReport.java`, `NetworkSummary.java`, `WifiLink.java`, `BatteryLink.java`, `LocationLink.java`, `MotionLink.java`, `MotionSensors.java`, `MotionAxes.java`, `HostSocket.java` |
| **Sharing, Installer, Settings** | `SettingsActivity.java`, `Ui.java`, `Dialogs.java`, `Installer.java`, `InstallActivity.java`, `InstallHistory.java`, `InstallJobs.java`, `IpaPayload.java`, `IpaSpace.java`, `GuestQuickActions.java`, `QuickButton.java`, `GuestClipboard.java`, `HomeReady.java`, `GuestShare.java`, `AndroidFolder.java`, `IosFiles.java`, `IosFileTree.java`, `SendActivity.java`, `SendToAndroid.java`, `LogProvider.java`, `LogShare.java`, `UpdateCheck.java`, `PerformanceOverlay.java` |

---

## `guest/` Module Breakdown (Xcode / iOS SDK Dependent)

| Path | Binary / Plugin | Purpose |
| --- | --- | --- |
| `guest/audio/` | `iDroidAudio.driver` | CoreAudio `AudioServerPlugIn` (`Speaker`, `Actuator`, `DigitalMic`, macOS volume/mute) |
| `guest/camera/` | `ISP.mediacapture` | Camera2 `FigCaptureDevice` / `FigCaptureStream` provider + `BWImageQueueSinkNode` preview hook |
| `guest/clipboard/` | Part of `Install.app` | Two-FIFO plain-text `UIPasteboard` bridge |
| `guest/dns/` | `idroid-dns` | `com.apple.dnssd.service` XPC listener + `127.0.0.1:53` DNS forwarder + `SCDynamicStore` publisher |
| `guest/installer/` | `idroid-installd` (+ dylibs) | IPA/TIPA installer daemon, ad-hoc Mach-O/entitlement signer, `home-ready`, quick actions, orientation lock, network check |
| `guest/location/` | `idroid-location` | `CLSimulationManager` bridge reading `net.idroid.location` |
| `guest/maps/` | `idroid-map-snapshot.dylib` | `MKMapSnapshotOptions` hook for Maps widget |
| `guest/panel/` | `idroid-sensors.dylib` | `CLLocationManager` heading + `CMMotionManager` hook reading `net.idroid.motion` |
| `guest/share/` | `Install.app`, `Share.appex`, `Folder.appex` | Companion app, Share extension, QuickLook preview, SAF `NSFileProviderExtension` |
