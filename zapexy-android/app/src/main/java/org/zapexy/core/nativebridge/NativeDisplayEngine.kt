package org.zapexy.core.nativebridge

import android.view.Surface
import org.json.JSONObject

enum class GraphicsBackend(val id: Int, val label: String) {
    VULKAN(0, "Vulkan"),
    OPENGLES(1, "OpenGL ES 3")
}

enum class PresentMode(val id: Int, val label: String) {
    FIFO(0, "FIFO (VSync)"),
    MAILBOX(1, "Mailbox"),
    IMMEDIATE(2, "Uncapped")
}

data class HudSummary(
    val backend: String = "Initializing",
    val gpu: String = "Probing...",
    val isAdreno650: Boolean = false,
    val presentMode: String = "-",
    val width: Int = 0,
    val height: Int = 0,
    val running: Boolean = false,
    val totalFrames: Long = 0,
    val fps: Double = 0.0,
    val avgIntervalMs: Double = 0.0,
    val p95Ms: Double = 0.0,
    val p99Ms: Double = 0.0,
    val jitterMs: Double = 0.0,
    val cpuMs: Double = 0.0,
    val gpuMs: Double = 0.0,
    val gpuTimingSupported: Boolean = false,
    val missedFrames: Int = 0,
    val error: String = ""
)

class NativeDisplayEngine {

    companion object {
        init {
            System.loadLibrary("zapexy_gfx")
        }
    }

    private var nativeHandle: Long = nativeCreate()

    fun release() {
        if (nativeHandle != 0L) {
            nativeDestroy(nativeHandle)
            nativeHandle = 0L
        }
    }

    fun onSurfaceCreated(surface: Surface, width: Int, height: Int) {
        if (nativeHandle != 0L) {
            nativeOnSurfaceCreated(nativeHandle, surface, width, height)
        }
    }

    fun onSurfaceChanged(width: Int, height: Int) {
        if (nativeHandle != 0L) {
            nativeOnSurfaceChanged(nativeHandle, width, height)
        }
    }

    fun onSurfaceDestroyed() {
        if (nativeHandle != 0L) {
            nativeOnSurfaceDestroyed(nativeHandle)
        }
    }

    fun setPaused(paused: Boolean) {
        if (nativeHandle != 0L) {
            nativeSetPaused(nativeHandle, paused)
        }
    }

    fun setBackend(backend: GraphicsBackend) {
        if (nativeHandle != 0L) {
            nativeSetBackend(nativeHandle, backend.id)
        }
    }

    fun setPresentMode(mode: PresentMode) {
        if (nativeHandle != 0L) {
            nativeSetPresentMode(nativeHandle, mode.id)
        }
    }

    fun setWorkloadConfig(windowCount: Int, shaderOctaves: Float, targetHz: Float) {
        if (nativeHandle != 0L) {
            nativeSetWorkloadConfig(nativeHandle, windowCount, shaderOctaves, targetHz)
        }
    }

    fun runAhbInteropProbe() {
        if (nativeHandle != 0L) {
            nativeRunAhbProbe(nativeHandle)
        }
    }

    fun getHudSummary(): HudSummary {
        if (nativeHandle == 0L) return HudSummary()
        return try {
            val obj = JSONObject(nativeGetHudSummary(nativeHandle))
            HudSummary(
                backend = obj.optString("backend", "-"),
                gpu = obj.optString("gpu", "Unknown"),
                isAdreno650 = obj.optBoolean("adreno650", false),
                presentMode = obj.optString("presentMode", "-"),
                width = obj.optInt("width", 0),
                height = obj.optInt("height", 0),
                running = obj.optBoolean("running", false),
                totalFrames = obj.optLong("totalFrames", 0L),
                fps = obj.optDouble("fps", 0.0),
                avgIntervalMs = obj.optDouble("avgIntervalMs", 0.0),
                p95Ms = obj.optDouble("p95Ms", 0.0),
                p99Ms = obj.optDouble("p99Ms", 0.0),
                jitterMs = obj.optDouble("jitterMs", 0.0),
                cpuMs = obj.optDouble("cpuMs", 0.0),
                gpuMs = obj.optDouble("gpuMs", 0.0),
                gpuTimingSupported = obj.optBoolean("gpuTiming", false),
                missedFrames = obj.optInt("missed", 0),
                error = obj.optString("error", "")
            )
        } catch (_: Exception) {
            HudSummary()
        }
    }

    fun getDiagnosticsJson(): String {
        if (nativeHandle == 0L) return "{}"
        return nativeGetDiagnosticsJson(nativeHandle)
    }

    fun startCompositor(ipcDir: String): Boolean {
        if (nativeHandle == 0L) return false
        return nativeStartCompositor(nativeHandle, ipcDir)
    }

    fun stopCompositor() {
        if (nativeHandle != 0L) nativeStopCompositor(nativeHandle)
    }

    fun setCompositorMode(enabled: Boolean) {
        if (nativeHandle != 0L) nativeSetCompositorMode(nativeHandle, enabled)
    }

    fun setDemoClientEnabled(enabled: Boolean) {
        if (nativeHandle != 0L) nativeSetDemoClientEnabled(nativeHandle, enabled)
    }

    fun setOutputFullscreen(fullscreen: Boolean) {
        if (nativeHandle != 0L) nativeSetOutputFullscreen(nativeHandle, fullscreen)
    }

    fun sendTouchEvent(action: Int, pointerId: Int, x: Float, y: Float, timeMs: Long) {
        if (nativeHandle != 0L) nativeOnTouchEvent(nativeHandle, action, pointerId, x, y, timeMs)
    }

    fun sendPointerEvent(action: Int, x: Float, y: Float, button: Int, timeMs: Long, scrollY: Float = 0f) {
        if (nativeHandle != 0L) nativeOnPointerEvent(nativeHandle, action, x, y, button, timeMs, scrollY)
    }

    fun sendKeyEvent(action: Int, evdevKeycode: Int, timeMs: Long) {
        if (nativeHandle != 0L) nativeOnKeyEvent(nativeHandle, action, evdevKeycode, timeMs)
    }

    fun getCompositorStatsJson(): String {
        if (nativeHandle == 0L) return "{}"
        return nativeGetCompositorStatsJson(nativeHandle)
    }

    private external fun nativeCreate(): Long
    private external fun nativeDestroy(handle: Long)
    private external fun nativeOnSurfaceCreated(handle: Long, surface: Surface, width: Int, height: Int)
    private external fun nativeOnSurfaceChanged(handle: Long, width: Int, height: Int)
    private external fun nativeOnSurfaceDestroyed(handle: Long)
    private external fun nativeSetPaused(handle: Long, paused: Boolean)
    private external fun nativeSetBackend(handle: Long, backendId: Int)
    private external fun nativeSetPresentMode(handle: Long, presentModeId: Int)
    private external fun nativeSetWorkloadConfig(
        handle: Long,
        windowCount: Int,
        shaderOctaves: Float,
        targetHz: Float
    )
    private external fun nativeRunAhbProbe(handle: Long)
    private external fun nativeGetHudSummary(handle: Long): String
    private external fun nativeGetDiagnosticsJson(handle: Long): String
    private external fun nativeStartCompositor(handle: Long, ipcDir: String): Boolean
    private external fun nativeStopCompositor(handle: Long)
    private external fun nativeSetCompositorMode(handle: Long, enabled: Boolean)
    private external fun nativeSetDemoClientEnabled(handle: Long, enabled: Boolean)
    private external fun nativeSetOutputFullscreen(handle: Long, fullscreen: Boolean)
    private external fun nativeOnTouchEvent(handle: Long, action: Int, pointerId: Int, x: Float, y: Float, timeMs: Long)
    private external fun nativeOnPointerEvent(handle: Long, action: Int, x: Float, y: Float, button: Int, timeMs: Long, scrollY: Float)
    private external fun nativeOnKeyEvent(handle: Long, action: Int, keycode: Int, timeMs: Long)
    private external fun nativeGetCompositorStatsJson(handle: Long): String
}
