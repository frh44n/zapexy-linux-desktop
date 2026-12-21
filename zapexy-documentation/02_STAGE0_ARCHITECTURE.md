# ZAPEXY — Stage 0 Architecture & Repository Design

**Deliverable:** `ZAPEXY Graphics Core APK` (`zapexy-android` + native C++ `libzapexy_gfx.so`)  
**Scope:** Native Android Graphics Prototype on Xiaomi Pad 6 (`pipa`) — NO chroot, NO KDE, NO Wayland server yet.

---

## 1. Complete Technical Architecture (Stage 0 → Stage 3 Evolution)

```
┌─────────────────────────────────────────────────────────────────────────┐
│                    ZAPEXY Android APK (Kotlin + Compose/Views)          │
│  ┌──────────────────────┐   ┌────────────────────────────────────────┐  │
│  │ MainActivity         │   │ Diagnostics & Benchmark Controller     │  │
│  │ - Fullscreen mode    │   │ - Display.Mode enumeration (60..144Hz) │  │
│  │ - Resizable window   │   │ - Surface.setFrameRate() negotiation   │  │
│  │ - Rotation handling  │   │ - Real-time HUD (FPS / GPU ms / P99)   │  │
│  │ - SurfaceView owner  │   │ - JSON/MD Hardware Report Exporter     │  │
│  └──────────┬───────────┘   └───────────────────┬────────────────────┘  │
└─────────────┼───────────────────────────────────┼───────────────────────┘
              │ Surface (ANativeWindow*)          │ JNI Control & Telemetry
              ▼                                   ▼
┌─────────────────────────────────────────────────────────────────────────┐
│                ZAPEXY Native Display Engine (C++20, NDK)                │
│                        libzapexy_gfx.so                                 │
│  ┌──────────────────────────────────────────────────────────────────┐   │
│  │ EngineController (Render Thread + Choreographer VSync Loop)      │   │
│  └───┬──────────────────────────────┬───────────────────────────┬───┘   │
│      │                              │                           │       │
│      ▼                              ▼                           ▼       │
│  ┌─────────────────────┐  ┌──────────────────────┐  ┌────────────────┐  │
│  │ VulkanRenderer      │  │ EglRenderer          │  │ HardwareProbe  │  │
│  │ - libvulkan.so      │  │ - EGL 1.4 / ES 3.2   │  │ - AHB alloc &  │  │
│  │ - Adreno 650 detect │  │ - Adreno GL_RENDERER │  │   EGLImage/VK  │  │
│  │ - Swapchain +       │  │ - Disjoint timer     │  │   import test  │  │
│  │   preTransform      │  │   query GPU timing   │  │ - ASurfaceCtrl │  │
│  │ - VkQueryPool GPU   │  │ - Instanced compositor│ │   layer probe  │  │
│  │   timestamp queries │  │   stress test scene  │  │ - /dev/kgsl-3d0│  │
│  │ - SPIR-V shaders    │  │                      │  │   /dev/ion stat│  │
│  └──────────┬──────────┘  └──────────┬───────────┘  └───────┬────────┘  │
└─────────────┼────────────────────────┼──────────────────────┼───────────┘
              │                        │                      │
              ▼                        ▼                      ▼
┌─────────────────────────────────────────────────────────────────────────┐
│         Qualcomm Android Graphics Stack (Stock Xiaomi Pad 6)            │
│   vulkan.adreno.so / libGLESv2_adreno.so / Gralloc / SurfaceFlinger     │
│                     ▼                                                   │
│        /dev/kgsl-3d0 (Adreno 650v3) + /dev/ion + Dual-DSI Display       │
└─────────────────────────────────────────────────────────────────────────┘
```

### Stage 0 Design Principles
1. **Zero Premature Assumptions:** Both **Vulkan 1.1+** and **OpenGL ES 3.2 (EGL)** backends render an identical **Compositor-Stress Test Scene** (layered translucent desktop windows, animated gradients, crisp hairline grids, rotating 3D/2D geometry, and configurable draw-load intensity) directly onto `ANativeWindow` backed by `SurfaceView`.
2. **True Hardware GPU Timing (Not Just CPU Frame Time):**
   - **Vulkan:** Uses `VK_QUERY_TYPE_TIMESTAMP` (`vkCmdWriteTimestamp`) at top-of-pipe / bottom-of-pipe around the render pass, converted via `VkPhysicalDeviceLimits::timestampPeriod`, alongside `vkAcquireNextImageKHR` + `vkQueuePresentKHR` wall-clock timings.
   - **OpenGL ES 3.2:** Uses `GL_EXT_disjoint_timer_query` (`GL_TIME_ELAPSED_EXT`) where supported, reporting both `gpuTimeMs` and `cpuSubmitMs`.
3. **Zero-Copy Buffer Interop Verification (`AHardwareBuffer` Probe):**
   - Stage 0 allocates a real `AHardwareBuffer` (`RGBA_8888`, `GPU_SAMPLED_IMAGE | GPU_COLOR_OUTPUT | COMPOSER_OVERLAY`), wraps it into `EGLClientBuffer` → `EGLImageKHR` → `GL_TEXTURE_2D` (and tests `VK_ANDROID_external_memory_android_hardware_buffer` import when supported), renders a diagnostic pattern, and reports pass/fail empirically.
   - Stage 0 also tests `ASurfaceControl_createFromWindow(ANativeWindow*, ...)` + `ASurfaceTransaction_setBuffer` availability (API 29+) so Stage 3 knows whether child `ASurfaceControl` zero-copy overlays work on Xiaomi HyperOS/MIUI.
4. **Windowing & Display Stress Tests:**
   - **Full-Screen Mode:** True `2880 × 1800` (landscape) / `1800 × 2880` (portrait) immersive `SurfaceView`.
   - **Resizable Window Mode:** Built-in draggable/resizable floating desktop viewport **plus** Android multi-window/freeform `resizeableActivity="true"` support so `surfaceChanged(w, h)` can be stress-tested dynamically.
   - **Refresh Rate Switching:** Live selector over `Display.getSupportedModes()` (60 / 90 / 120 / 144 Hz) combined with `Surface.setFrameRate()` and `AChoreographer` / `Choreographer` vsync-interval measurement.

---

## 2. Repository Structure (`ZAPEXY/`)

```
ZAPEXY/
├── zapexy-android/                 # Stage 0 (active) & Production Android APK
│   ├── build.gradle.kts
│   ├── settings.gradle.kts
│   ├── gradle.properties
│   └── app/
│       ├── build.gradle.kts
│       └── src/main/
│           ├── AndroidManifest.xml
│           ├── java/org/zapexy/core/
│           │   ├── MainActivity.kt
│           │   ├── ui/ZapexySurfaceView.kt
│           │   ├── ui/HudOverlayController.kt
│           │   ├── diagnostics/DisplayModeManager.kt
│           │   ├── diagnostics/HardwareReportExporter.kt
│           │   └── nativebridge/NativeDisplayEngine.kt
│           ├── cpp/
│           │   ├── CMakeLists.txt
│           │   ├── jni_bridge.cpp
│           │   ├── engine/EngineController.h / .cpp
│           │   ├── engine/FrameMetrics.h / .cpp
│           │   ├── gfx/VulkanRenderer.h / .cpp
│           │   ├── gfx/EglRenderer.h / .cpp
│           │   ├── gfx/AhbInteropProbe.h / .cpp
│           │   ├── probe/SystemProbe.h / .cpp
│           │   └── shaders/
│           │       ├── compositor_scene.vert
│           │       └── compositor_scene.frag
│           └── res/
├── zapexy-runtime/                 # Stage 2: Privileged Rust Chroot & KernelSU supervisor (scaffold)
├── zapexy-compositor/              # Stage 3: ZapexyCompositor Wayland host (scaffold)
├── zapexy-linux/                   # Stage 1 & 4: Arch Linux ARM64 & KDE Plasma rootfs configs (scaffold)
├── zapexy-build-system/            # Reproducible build & verification scripts
└── zapexy-documentation/           # Feasibility report, architecture, build & validation guides
```

---

## 3. Required Dependencies (Stage 0)

### Linux Development Host (Ubuntu 24.04 LTS x86_64)
- **JDK:** OpenJDK 17 or 21 (`JAVA_HOME=/usr/lib/jvm/java-21-openjdk-amd64`)
- **Android SDK:** `platforms;android-35` (compileSdk 35, targetSdk 34, minSdk 30), `build-tools;35.0.0`, `platform-tools` (`adb`)
- **Android NDK:** `ndk;27.3.13750724` (includes Clang 18, `glslc` SPIR-V compiler, NDK Vulkan/EGL/AHardwareBuffer/ASurfaceControl headers)
- **CMake & Ninja:** CMake `3.31.6` (or `3.22.1+`) and Ninja
- **Gradle:** Gradle `8.8` / AGP `8.5.2` + Kotlin `1.9.25`

### Android Application Libraries (`zapexy-android`)
- `androidx.core:core-ktx`
- `androidx.appcompat:appcompat`
- `com.google.android.material:material`
- `androidx.constraintlayout:constraintlayout`
- `org.jetbrains.kotlinx:kotlinx-coroutines-android`
- Native NDK system libraries only (no heavy external third-party C++ deps in Stage 0):
  - `android`, `nativewindow`, `log`, `EGL`, `GLESv3`, `vulkan`, `jnigraphics`
