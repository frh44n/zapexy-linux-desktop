# ZAPEXY Stage 0 — Build, Installation, Hardware Validation & Benchmarking Guide

**Deliverable:** `zapexy-graphics-core-stage0-debug.apk` (`org.zapexy.core`)

---

## 1. Linux PC Build Environment Configuration (Ubuntu 24.04 LTS)

### 1.1 System Packages
```bash
sudo apt-get update
sudo apt-get install -y \
  openjdk-21-jdk \
  android-sdk-platform-tools-common \
  git curl unzip zip python3 cmake ninja-build
```

### 1.2 Android SDK, NDK, and CMake
Install Android SDK Command-Line Tools (if not already present under `~/Android/Sdk` or `/opt/android-sdk`), then install the exact pinned components:

```bash
export ANDROID_HOME=/opt/android-sdk   # or $HOME/Android/Sdk
export JAVA_HOME=/usr/lib/jvm/java-21-openjdk-amd64
export PATH="$ANDROID_HOME/cmdline-tools/latest/bin:$ANDROID_HOME/platform-tools:$PATH"

yes | sdkmanager --licenses
sdkmanager \
  "platforms;android-35" \
  "build-tools;35.0.0" \
  "platform-tools" \
  "ndk;27.3.13750724" \
  "cmake;3.31.6"
```

---

## 2. Linux PC Build Instructions

From the `ZAPEXY/` repository root:

```bash
chmod +x zapexy-build-system/build_stage0.sh zapexy-build-system/install_and_collect_stage0.sh
./zapexy-build-system/build_stage0.sh
```

Or invoke Gradle directly inside `zapexy-android/`:

```bash
cd zapexy-android
./gradlew :app:assembleDebug --no-daemon
```

**Expected Output:**
- `zapexy-android/app/build/outputs/apk/debug/app-debug.apk`
- Copied and checksummed at `dist/zapexy-graphics-core-stage0-debug.apk` (+ `.sha256`)
- Contains `lib/arm64-v8a/libzapexy_gfx.so`, `lib/arm64-v8a/libc++_shared.so`, and NDK `glslc` + `spirv-val` validated SPIR-V shaders.

---

## 3. Xiaomi Pad 6 (`pipa`) Installation Instructions

1. On the Xiaomi Pad 6, enable **Developer Options** → **USB Debugging** (and **Install via USB** if prompted by MIUI/HyperOS).
2. Connect the tablet over USB and verify ADB recognition:
   ```bash
   adb devices -l
   ```
3. Install and launch the APK:
   ```bash
   ./zapexy-build-system/install_and_collect_stage0.sh
   ```
   Or manually:
   ```bash
   adb install -r dist/zapexy-graphics-core-stage0-debug.apk
   adb shell am start -n org.zapexy.core/.MainActivity
   ```

---

## 4. Hardware Validation Procedure (On-Device Checklist)

Execute each check in order on the physical Xiaomi Pad 6 (`pipa`) and record the actual measured values (do NOT assume pass status without device evidence):

### Test 1 — Adreno 650 & Graphics Stack Detection
1. Launch **ZAPEXY Graphics Core** in **Vulkan** mode.
2. Confirm the top-right badge reads **`ADRENO 650 OK`** and the HUD `GPU` field shows **`Adreno (TM) 650`** (vendor `0x5143`).
3. Switch `Backend` to **`OpenGL ES 3`** and verify `GL_RENDERER` also reports **`Adreno (TM) 650`** (confirming hardware GPU execution rather than SwiftShader/llvmpipe).

### Test 2 — Native `2880 × 1800` Resolution & Rotation
1. Ensure **`View: Fullscreen`** is active in landscape orientation.
2. Verify `Viewport` reads **`2880x1800`** (or `1800x2880` in portrait).
3. Inspect the 1px green border frame and 16px/64px calibration grid lines for crispness with zero clipping or scaling blur.
4. Rotate the tablet through **0° → 90° → 180° → 270°**: confirm `Rot:` updates cleanly, swapchain rebuilds without crashes or inverted image, and rendering resumes immediately.

### Test 3 — Refresh Rate Verification (up to 144 Hz)
1. Tap **`Refresh:`** repeatedly to cycle through every `Display.Mode` reported by `pipa` (expected modes: 60 / 90 / 120 / 144 Hz depending on HyperOS/MIUI setting).
2. With `Mode: FIFO (VSync)` active, verify **`VSync:`** (Choreographer) and **`FPS:`** track the selected mode.
   > **Note:** If MIUI/HyperOS caps third-party apps to 60 Hz unless enabled in *Settings → Display → Refresh rate*, check Android `Settings` and test `144 Hz` custom mode explicitly; record which modes actually lock at >60 Hz in the exported report.

### Test 4 — Resizable Windowed Mode (In-App + System Multi-Window)
1. Tap **`View: Fullscreen`** → switches to **`View: Windowed`**.
2. Drag the window titlebar across the screen; drag the bottom-right **`◢`** resize handle continuously and tap presets (`1280x720`, `1920x1080`, `2560x1600`).
3. Confirm `Viewport` dimensions update live in both the titlebar and HUD without frame corruption, Vulkan `OUT_OF_DATE` stalls, or Activity restart.
4. Also test HyperOS split-screen / floating window mode (`resizeableActivity="true"`) from Android Recents.

### Test 5 — `AHardwareBuffer`, `EGLImage`, Vulkan & `ASurfaceControl` Empirical Probe
1. Tap **`Probe AHB / SC`**.
2. Verify status readout (`AHB=true | EGLImg=true | VkAHB=true | VkDmaBuf=... | SurfaceCtrl=true`) — paying special attention to **`VkDmaBuf`** and **`SurfaceCtrl`**, because kernel `4.19.157` behavior here determines whether Stage 3 uses direct DMA-BUF import or Android-owned `AHardwareBuffer` allocation.

### Test 6 — Optional Read-Only KernelSU Root & KGSL Inspection
1. Tap **`Probe Root (KSU)`** and authorize root if prompted by KernelSU.
2. Confirm the report records `uid=0`, current SELinux mode (`Enforcing`), and exact permissions/labels of `/dev/kgsl-3d0`, `/dev/ion`, `/dev/dma_heap`, and `/dev/dri`.

---

## 5. Performance Benchmarking Procedure

1. Select **`Load: Stress (96)`** (96 layered translucent compositor windows + 14 shader octaves).
2. Tap **`Bench Sweep (8s)`** to execute an automated, controlled back-to-back sweep:
   - Phase A: **Vulkan FIFO (VSync)** — measures locked frame pacing (`FPS`, `avg`, `P95`, `P99`, jitter `σ`, `CPU submit ms`, `HW GPU exec ms` via `VkQueryPool` timestamps).
   - Phase B: **Vulkan Uncapped (`MAILBOX` / `IMMEDIATE`)** — measures raw Adreno 650 compositor headroom above refresh cap.
   - Phase C: **OpenGL ES 3.2 VSync** — measures GLES baseline + `GL_EXT_disjoint_timer_query` GPU time for direct Vulkan vs GLES comparison.
3. Also measure thermal/sustained pacing by leaving **`Load: Heavy (48)`** running in **Vulkan FIFO** at max refresh rate for 5 minutes and checking `Missed` frames and `HW GPU ms` drift via ADB (`dumpsys SurfaceFlinger --latency` and `adb shell cat /sys/class/kgsl/kgsl-3d0/gpuclk` if rooted).
4. Tap **`Inspect & Export Hardware Report`**, then pull the generated JSON & Markdown files back to the Linux PC:
   ```bash
   adb pull /sdcard/Android/data/org.zapexy.core/files/reports/ ./out/reports/
   ```
5. Review the pulled `zapexy_stage0_report_*.md` and `zapexy_stage0_report_*.json` before proceeding to Stage 1 & Stage 2.
