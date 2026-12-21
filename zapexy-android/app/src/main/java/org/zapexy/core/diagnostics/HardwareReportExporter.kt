package org.zapexy.core.diagnostics

import android.content.Context
import android.os.Build
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.TimeUnit

data class RootProbeResult(
    val executed: Boolean = false,
    val rootGranted: Boolean = false,
    val output: String = "Not run (tap Probe Root & KGSL to test KernelSU access)"
)

data class ExportedReport(
    val jsonFile: File,
    val markdownFile: File,
    val markdownContent: String
)

object HardwareReportExporter {

    /**
     * Executes a strictly fixed, read-only KernelSU diagnostic inspection only when
     * explicitly requested by the user. Never executes arbitrary command strings.
     */
    fun runReadOnlyRootProbe(): RootProbeResult {
        val fixedCommand = arrayOf(
            "su",
            "-c",
            "id; getenforce 2>&1; ls -lZ /dev/kgsl-3d0 /dev/ion /dev/dma_heap /dev/dri 2>&1; " +
                "cat /sys/class/kgsl/kgsl-3d0/gpu_model /sys/class/kgsl/kgsl-3d0/max_gpuclk 2>&1"
        )
        return try {
            val proc = ProcessBuilder(*fixedCommand)
                .redirectErrorStream(true)
                .start()
            val finished = proc.waitFor(5, TimeUnit.SECONDS)
            if (!finished) {
                proc.destroyForcibly()
                return RootProbeResult(
                    executed = true,
                    rootGranted = false,
                    output = "Timed out waiting for su authorization"
                )
            }
            val text = proc.inputStream.bufferedReader().readText().trim()
            val granted = proc.exitValue() == 0 && text.contains("uid=0")
            RootProbeResult(
                executed = true,
                rootGranted = granted,
                output = if (text.isNotEmpty()) text else "exit=${proc.exitValue()}"
            )
        } catch (t: Throwable) {
            RootProbeResult(
                executed = true,
                rootGranted = false,
                output = "su invocation failed: ${t.message}"
            )
        }
    }

    fun exportReport(
        context: Context,
        nativeDiagnosticsJson: String,
        compositorStatsJson: String = "{}",
        displayModeManager: DisplayModeManager,
        surfaceWidth: Int,
        surfaceHeight: Int,
        isFullscreen: Boolean,
        rootProbe: RootProbeResult,
        sweepLog: String
    ): ExportedReport {
        val nativeObj = try {
            JSONObject(nativeDiagnosticsJson)
        } catch (_: Exception) {
            JSONObject()
        }
        val wlObj = try {
            JSONObject(compositorStatsJson)
        } catch (_: Exception) {
            JSONObject()
        }

        val androidObj = JSONObject().apply {
            put("manufacturer", Build.MANUFACTURER)
            put("model", Build.MODEL)
            put("device", Build.DEVICE)
            put("board", Build.BOARD)
            put("hardware", Build.HARDWARE)
            put("socModel", if (Build.VERSION.SDK_INT >= 31) Build.SOC_MODEL else "unknown")
            put("androidRelease", Build.VERSION.RELEASE)
            put("sdkInt", Build.VERSION.SDK_INT)
            put("supportedAbis", JSONArray(Build.SUPPORTED_ABIS.toList()))
            put("surfaceViewport", "${surfaceWidth}x${surfaceHeight}")
            put("layoutMode", if (isFullscreen) "fullscreen" else "windowed")
            put("rotationDegrees", displayModeManager.getRotationDegrees())
            put("measuredDisplayVsyncHz", displayModeManager.measuredDisplayHz)
            put("activeDisplayMode", displayModeManager.getActiveMode()?.label() ?: "unknown")
            put("supportedDisplayModes", JSONArray().apply {
                displayModeManager.getSupportedModes().forEach { put(it.label()) }
            })
        }

        val rootObj = JSONObject().apply {
            put("executed", rootProbe.executed)
            put("rootGranted", rootProbe.rootGranted)
            put("output", rootProbe.output)
        }

        val fullJson = JSONObject().apply {
            put("generatedAt", SimpleDateFormat("yyyy-MM-dd'T'HH:mm:ssZ", Locale.US).format(Date()))
            put("android", androidObj)
            put("native", nativeObj)
            put("waylandCompositor", wlObj)
            put("rootProbe", rootObj)
            if (sweepLog.isNotEmpty()) {
                put("benchmarkSweep", sweepLog)
            }
        }

        val md = buildMarkdown(androidObj, nativeObj, wlObj, rootProbe, sweepLog)

        val reportsDir = File(context.getExternalFilesDir(null), "reports").apply { mkdirs() }
        val stamp = SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(Date())
        val jsonFile = File(reportsDir, "zapexy_stage3_report_$stamp.json")
        val mdFile = File(reportsDir, "zapexy_stage3_report_$stamp.md")

        jsonFile.writeText(fullJson.toString(2))
        mdFile.writeText(md)

        return ExportedReport(jsonFile, mdFile, md)
    }

    private fun buildMarkdown(
        androidObj: JSONObject,
        nativeObj: JSONObject,
        wlObj: JSONObject,
        rootProbe: RootProbeResult,
        sweepLog: String
    ): String {
        val sys = nativeObj.optJSONObject("system") ?: JSONObject()
        val nodes = sys.optJSONObject("nodes") ?: JSONObject()
        val vk = nativeObj.optJSONObject("vulkan") ?: JSONObject()
        val vkExt = vk.optJSONObject("extensions") ?: JSONObject()
        val egl = nativeObj.optJSONObject("egl") ?: JSONObject()
        val eglExt = egl.optJSONObject("extensions") ?: JSONObject()
        val ahb = nativeObj.optJSONObject("ahbInteropProbe") ?: JSONObject()
        val tel = nativeObj.optJSONObject("telemetry") ?: JSONObject()

        return buildString {
            appendLine("# ZAPEXY Stage 4 Hardware Validation Report")
            appendLine()
            appendLine("## 1. Device & Display")
            appendLine("- **Device / Model:** ${androidObj.optString("manufacturer")} ${androidObj.optString("model")} (`${androidObj.optString("device")}`, board=`${androidObj.optString("board")}`)")
            appendLine("- **SoC:** `${androidObj.optString("socModel")}` | **Android:** ${androidObj.optString("androidRelease")} (API ${androidObj.optInt("sdkInt")})")
            appendLine("- **Active Viewport:** `${androidObj.optString("surfaceViewport")}` (${androidObj.optString("layoutMode")}), Rotation `${androidObj.optInt("rotationDegrees")}°`")
            appendLine("- **Active Display Mode:** ${androidObj.optString("activeDisplayMode")}")
            appendLine("- **Choreographer VSync Measured:** ${"%.2f".format(Locale.US, androidObj.optDouble("measuredDisplayVsyncHz"))} Hz")
            appendLine("- **Supported Modes:** ${androidObj.optJSONArray("supportedDisplayModes")}")
            appendLine()
            appendLine("## 2. Kernel & Device Nodes (App Sandbox)")
            appendLine("- **Kernel:** `${sys.optString("kernelSysname")} ${sys.optString("kernelRelease")}` (`${sys.optString("arch")}`)")
            appendLine("- **CPU:** ${sys.optInt("cpuOnlineCores")} online cores, max `${sys.optInt("cpuMaxFreqMhz")} MHz`")
            appendLine("- **SELinux (app view):** ${sys.optString("selinux")}")
            appendLine("- **`/dev/kgsl-3d0`:** ${nodes.optJSONObject("kgsl3d0")}")
            appendLine("- **`/dev/ion`:** ${nodes.optJSONObject("ion")}")
            appendLine("- **`/dev/dma_heap/system`:** ${nodes.optJSONObject("dmaHeapSystem")}")
            appendLine("- **`/dev/dri/renderD128`:** ${nodes.optJSONObject("driRenderD128")}")
            appendLine("- **Notes:** ${sys.optString("notes")}")
            appendLine()
            appendLine("## 3. Vulkan & EGL Graphics Stack")
            appendLine("- **Vulkan Probed:** ${vk.optBoolean("probed")} | **Device:** `${vk.optString("deviceName")}` (vendor=`${vk.optString("vendorId")}`, device=`${vk.optString("deviceId")}`, api=`${vk.optString("apiVersion")}`)")
            appendLine("- **Adreno 650 Detected (Vulkan):** ${vk.optBoolean("isAdreno650")} | **Timestamp Queries:** ${vk.optBoolean("timestampSupported")} (${vk.optDouble("timestampPeriodNs")} ns/tick)")
            appendLine("- **Vulkan Extensions:** `AHB=${vkExt.optBoolean("VK_ANDROID_external_memory_android_hardware_buffer")}`, `EXT_MEM_FD=${vkExt.optBoolean("VK_KHR_external_memory_fd")}`, `DMA_BUF=${vkExt.optBoolean("VK_EXT_external_memory_dma_buf")}`, `DRM_MOD=${vkExt.optBoolean("VK_EXT_image_drm_format_modifier")}`, `SEMAPHORE_FD=${vkExt.optBoolean("VK_KHR_external_semaphore_fd")}`")
            appendLine("- **EGL/GLES Probed:** ${egl.optBoolean("probed")} | **Renderer:** `${egl.optString("glRenderer")}` | **Version:** `${egl.optString("glVersion")}`")
            appendLine("- **EGL Extensions:** `GET_NATIVE_CLIENT_BUF=${eglExt.optBoolean("EGL_ANDROID_get_native_client_buffer")}`, `IMG_NATIVE_BUF=${eglExt.optBoolean("EGL_ANDROID_image_native_buffer")}`, `NATIVE_FENCE=${eglExt.optBoolean("EGL_ANDROID_native_fence_sync")}`, `EGL_DMA_BUF=${eglExt.optBoolean("EGL_EXT_image_dma_buf_import")}`, `GL_EXT_MEM_FD=${eglExt.optBoolean("GL_EXT_memory_object_fd")}`, `TIMER_QUERY=${eglExt.optBoolean("GL_EXT_disjoint_timer_query")}`")
            appendLine()
            appendLine("## 4. AHardwareBuffer & ASurfaceControl Empirical Probe")
            appendLine("- **Probe Executed:** ${ahb.optBoolean("ran")}")
            appendLine("- **AHB Allocate:** ${ahb.optBoolean("ahbAllocateOk")} — ${ahb.optString("ahbDetail")}")
            appendLine("- **EGLImage Import:** ${ahb.optBoolean("eglImageImportOk")} — ${ahb.optString("eglImageDetail")}")
            appendLine("- **Vulkan AHB Import:** ${ahb.optBoolean("vulkanAhbImportOk")} — ${ahb.optString("vulkanAhbDetail")}")
            appendLine("- **Vulkan DMA-BUF Importable:** ${ahb.optBoolean("vulkanDmaBufPropsSupported")} — ${ahb.optString("vulkanDmaBufDetail")}")
            appendLine("- **ASurfaceControl Tx:** ${ahb.optBoolean("surfaceControlTxOk")} — ${ahb.optString("surfaceControlDetail")}")
            appendLine()
            appendLine("## 5. Live Frame Telemetry Snapshot")
            appendLine("- **FPS:** ${"%.1f".format(Locale.US, tel.optDouble("fps"))} | **Avg Interval:** ${"%.2f".format(Locale.US, tel.optDouble("avgFrameIntervalMs"))} ms | **P95:** ${"%.2f".format(Locale.US, tel.optDouble("p95FrameIntervalMs"))} ms | **P99:** ${"%.2f".format(Locale.US, tel.optDouble("p99FrameIntervalMs"))} ms | **Jitter σ:** ${"%.2f".format(Locale.US, tel.optDouble("jitterStdDevMs"))} ms")
            appendLine("- **CPU Submit:** ${"%.3f".format(Locale.US, tel.optDouble("avgCpuSubmitMs"))} ms | **Hardware GPU Exec:** ${"%.3f".format(Locale.US, tel.optDouble("avgGpuExecMs"))} ms (supported=${tel.optBoolean("gpuTimingSupported")})")
            appendLine("- **Total Frames:** ${tel.optLong("totalFrames")} | **Missed Budget Frames:** ${tel.optInt("missedTargetFrames")}")
            if (sweepLog.isNotEmpty()) {
                appendLine()
                appendLine("## 6. Automated Benchmark Sweep")
                appendLine("```")
                appendLine(sweepLog.trim())
                appendLine("```")
            }
            appendLine()
            appendLine("## 7. KernelSU Root & KGSL Probe")
            appendLine("- **Executed:** ${rootProbe.executed} | **Root Granted:** ${rootProbe.rootGranted}")
            appendLine("```")
            appendLine(rootProbe.output)
            appendLine("```")
            appendLine()
            appendLine("## 8. Stage 3 ZapexyCompositor (Wayland)")
            appendLine("- **Running:** ${wlObj.optBoolean("running")} | **Wayland Mode:** ${wlObj.optBoolean("compositorMode")} | **Demo Client:** ${wlObj.optBoolean("demoRunning")}")
            appendLine("- **Socket:** `${wlObj.optString("socketPath")}` | **AHB Broker:** `${wlObj.optString("brokerSocketPath")}`")
            appendLine("- **Clients / Surfaces / Toplevels:** ${wlObj.optInt("clients")} / ${wlObj.optInt("surfaces")} / ${wlObj.optInt("toplevels")}")
            appendLine("- **Commits:** total=${wlObj.optLong("commits")}, shm=${wlObj.optLong("shmCommits")}, dmabuf=${wlObj.optLong("dmabufCommits")}, rejected=${wlObj.optLong("dmabufRejects")}")
            appendLine("- **Inputs Dispatched:** ${wlObj.optLong("inputs")} | **Demo Frames:** ${wlObj.optLong("demoFrames")} | **Demo Touches:** ${wlObj.optLong("demoTouches")}")
            appendLine("- **Client Title:** `${wlObj.optString("title")}` | **Error:** `${wlObj.optString("error")}`")
        }
    }
}
