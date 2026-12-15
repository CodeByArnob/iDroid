<!-- SPDX-License-Identifier: GPL-3.0-or-later -->

# iOS Runtime Next — Device Compatibility Matrix & Capability Requirements

Baseline commit: `aece28c4397b62867bc1e15aee2493803c16ffad` (`upstream/main`).

> **Policy:** Devices are classified strictly by hardware/kernel/Vulkan capabilities and verified test evidence. Never mark `UNTESTED` or `UNSUPPORTED` targets as `PASS`.

---

## 1. Capability Requirements (Observed in Source)

### CPU (`app/src/dev/idroid/panel/Setup.java`, `kernel/bsd_sysctl.cpp`, `kernel/isa_compat.cpp`, `tools/fwprep/cache.go`)
- **Required:** `arm64-v8a` ABI (`Build.SUPPORTED_64_BIT_ABIS`) + LSE atomics (`"atomics"` in `/proc/cpuinfo` `Features` / `HWCAP_ATOMICS`). CPUs lacking LSE atomics (e.g., Cortex-A53/A73) are **UNSUPPORTED**.
- **Optional / Rewritten or Emulated:** `lrcpc` (`LDAPR` -> `LDAR` in `fwprep cache -ldar`), `paca` / `pacg` (`-nopauth` rewrite + `isa_compat.cpp`), `jscvt`, `sha3` (`Setup.java:49`).
- **Topology:** `kernel/cpu_topo.h` and `gpu/host/gpu_perf.hpp` parse `/sys/devices/system/cpu/cpufreq/policy*` and `Cpus_allowed_list` for P-core/E-core classification (`hw.perflevel*` and frame-thread pinning requiring `>= 4` P-cores).

### Kernel (`app/src/dev/idroid/panel/Setup.java`, `kernel/signals.cpp`, `kernel/fileport.cpp`)
- **Without PAuth:** Linux `4.19+` (`MAP_FIXED_NOREPLACE`, `Setup.java:144-153`).
- **With PAuth:** Linux `5.13+` or backported `PR_PAC_SET_ENABLED_KEYS` (`prctl(60, 0, ...)` in `Setup.java:157`).
- **Android Process Limits:** Android 12+ (`SDK >= 31`) monitors `settings_enable_monitor_phantom_procs` (default limit 32 child processes), which must be disabled in Developer Options or via `device_config` (`Setup.java:231-262`).
- **FD Transfer:** `pidfd_getfd` preferred; Unix `SCM_RIGHTS` relay fallback (`kernel/fileport.cpp`).

### Memory & Storage (`app/src/dev/idroid/panel/Setup.java`, `kernel/proc.cpp`, `app/src/dev/idroid/panel/CameraLink.java`)
- **RAM:** 6 GB minimum for iOS, 8 GB recommended, 4 GB experimental (`README.md:97`). `CameraLink` disables `STILL` capture above preview-only threshold (`<= 9 GiB` RAM).
- **Storage:** ~50 GB free for phone (`Device.PHONE.storageNeeded`), ~24 GB for watch, ~65 GB for Mac (`Device.java:26, 35, 63`).

### Graphics / Vulkan (`app/src/dev/idroid/panel/Gpu.java`, `gpu/README.md`, `gpu/host/vulkan_adapt.c`, `gpu/patches/metal2vulkan/`)
- **Android Floor:** Android 10 (`SDK 29`) uses CPU rendering; `gpu-host` requires Android 11+ (`SDK >= 30`, `pthread_cond_clockwait` + `memfd_create`, `Gpu.java:43-46`).
- **Driver Tiers (`Gpu.Probe`):**
  1. **Full (`YES`)**: Passes `metal2vulkan` full floor (`backboardd` + apps on GPU).
  2. **Small Floor (`APPS`, `M2V_SMALL_FLOOR=1`)**: Omits `shaderOutputLayer` / uses 512 compute workgroup invocations (`backboardd` runs on CPU via `--gpu-not backboardd`).
  3. **Vulkan 1.3 Adapter (`--adapt`, `vulkan_adapt.c`)**: Translates Vulkan 1.1/1.2 extensions (`synchronization2`, `dynamicRendering`, `extendedDynamicState`, `maintenance4`, SPIR-V 1.4 lowering) when buffer device address, timeline semaphores, descriptor indexing, and 512-thread compute workgroups are present.
  4. **Services-Only (`SERVICES`)**: Accelerates `MercuryPosterExtension`, `CollectionsPoster`, and `cameracaptured` only (`--gpu-only`).
  5. **Bundled Mesa Drivers (`--driver`, `libidroid_vulkan.so`)**: Turnip (`libvulkan_freedreno.so`) for Adreno 6xx/7xx and experimental PanVK (`libvulkan_panfrost.so`) for Mali Bifrost/Valhall (`EXPERIMENTAL`).
  6. **CPU Fallback (`NO_HOST` / `REFUSED`)**: Core Animation software renderer with `CA_DISABLE_ASYNCHRONOUS=1`.

---

## 2. Observed & Documented SoC / GPU Compatibility Status

> Upstream evidence below is summarized from `KNOWN-ISSUES.md`, `gpu/README.md`, and `docs/gpu/*.md`. Local hardware verification in this workspace is currently **UNTESTED** (no physical devices attached).

| SoC / GPU Family | Driver Path | Documented Upstream Status | Local Verification Status | Key Known Constraints |
| --- | --- | --- | --- | --- |
| Qualcomm Adreno 840 | Qualcomm proprietary (`Vulkan 1.4.295`) | Supported (primary upstream test device) | **UNTESTED** | Requires two-subpass FlexRender workaround (`VK_DRIVER_ID_QUALCOMM_PROPRIETARY`), `OpBitcast` 64-bit split workaround; `Gap::HeapTexture` on Shared `RGBA8Unorm`, `YCBCR8_444_2P` precision gap |
| Qualcomm Adreno 750 / 825 / 829 / 830 | Qualcomm proprietary | Supported (first-boot & 830 descriptor rebind fixes) | **UNTESTED** | Adreno 750 lacks `VK_EXT_rasterization_order_attachment_access` and has narrow uint->float fold; Adreno 830 lacks `VK_KHR_maintenance8` and needs descriptor rebind |
| Qualcomm Adreno 740 (SD 8 Gen 2) | Mesa Turnip (`--driver`) | Supported via Turnip | **UNTESTED** | Proprietary `V@0676` below floor; `TU_DEBUG=noubwc` safe default avoids UBWC black dots; Linux 5.15 lacks KGSL calibrated timestamps |
| Qualcomm Adreno 730 / 6xx / SM6475 / SM7750 | Proprietary / Turnip | Mixed / Open issues (`#2136`, `#2075`, `#61`) | **UNTESTED** | Adreno 6xx Turnip omits `storageBuffer8BitAccess`; `Gpu.java:90-94` hardcodes `SM6475` Turnip preference; SM7750 host exit (`#2075`) |
| ARM Mali-G715 / Mali-G2 Ultra NX / Immortalis-G925 | ARM proprietary (`v1.r54p3` / `v1.r56p0`) | Supported (floor relaxations + non-coherent import) | **UNTESTED** | Missing `nullDescriptor` (guarded fallback), optional `logicOp`/`dualSrcBlend`; G715 compiler crashes on dual-src `BGR10_XR` |
| ARM Mali-G78 (Tensor / Exynos 2100) | ARM proprietary (`r38p0` / `r54p3`) | `APPS` / `SERVICES` (`M2V_SMALL_FLOOR`, `--adapt` on 1.1) | **UNTESTED** | Lacks `shaderOutputLayer` / 1024 workgroups; `r38p0` hides `shaderInt64` (`vulkan_adapt.c` override) |
| ARM Mali-G615 (Dimensity 8350 / 7300) | ARM proprietary (`r44p1`) | Tested on Edge 60 Pro; open perf/boot issues (`#2146`, `#2151`, `#472`) | **UNTESTED** | Missing `dualSrcBlend` refuses `fixed_frag_lph_cph` on multitasking close; saturation under load (`#2146`) |
| ARM Mali (PanVK) | Mesa PanVK (`--driver`) | Experimental | **UNTESTED** | Needs `CPU_READ_OFTEN` ImageReader usage and 200 ms acquire-fence poll (`display_out.hpp`) |
| PowerVR C-Series / D-Series (Tensor G5/G6) | Imagination (`26.1`, Vulkan 1.4) | Supported | **UNTESTED** | `shaderOutputViewportIndex` optional; volatile image memory-model fix; edge derivative poison with `VK_EXT_shader_tile_image` (`#663`); slow pipeline compile |
| Samsung Xclipse 940 | Proprietary | Partial / untested on `main` | **UNTESTED** | Eager compute pipeline creation caused 1.4 GB RSS spike (deferred compute patch added) |
| Android Emulator (arm64) | CPU / SwiftShader | Supported on CPU path | **UNTESTED** | CPU rendering only; ~3× slower first boot when panel is foreground |
