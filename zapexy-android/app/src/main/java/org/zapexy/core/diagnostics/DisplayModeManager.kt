package org.zapexy.core.diagnostics

import android.app.Activity
import android.os.Build
import android.view.Choreographer
import android.view.Display
import android.view.Surface
import kotlin.math.roundToInt

data class DisplayModeInfo(
    val modeId: Int,
    val width: Int,
    val height: Int,
    val refreshRate: Float
) {
    fun label(): String = "${width}x${height} @ ${refreshRate.roundToInt()} Hz (id=$modeId)"
    fun shortLabel(): String = "${refreshRate.roundToInt()} Hz"
}

class DisplayModeManager(private val activity: Activity) {

    private var choreographerRunning = false
    private var lastVsyncNs = 0L
    private var smoothedIntervalMs = 0.0
    @Volatile
    var measuredDisplayHz: Double = 0.0
        private set

    private val frameCallback = object : Choreographer.FrameCallback {
        override fun doFrame(frameTimeNanos: Long) {
            if (!choreographerRunning) return
            if (lastVsyncNs > 0L && frameTimeNanos > lastVsyncNs) {
                val dtMs = (frameTimeNanos - lastVsyncNs) / 1_000_000.0
                if (dtMs in 2.0..200.0) {
                    smoothedIntervalMs = if (smoothedIntervalMs <= 0.0) {
                        dtMs
                    } else {
                        smoothedIntervalMs * 0.90 + dtMs * 0.10
                    }
                    measuredDisplayHz = 1000.0 / smoothedIntervalMs
                }
            }
            lastVsyncNs = frameTimeNanos
            Choreographer.getInstance().postFrameCallback(this)
        }
    }

    fun startVsyncMonitor() {
        if (choreographerRunning) return
        choreographerRunning = true
        lastVsyncNs = 0L
        smoothedIntervalMs = 0.0
        Choreographer.getInstance().postFrameCallback(frameCallback)
    }

    fun stopVsyncMonitor() {
        choreographerRunning = false
        Choreographer.getInstance().removeFrameCallback(frameCallback)
    }

    fun getCurrentDisplay(): Display? {
        return if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            activity.display
        } else {
            @Suppress("DEPRECATION")
            activity.windowManager.defaultDisplay
        }
    }

    fun getSupportedModes(): List<DisplayModeInfo> {
        val display = getCurrentDisplay() ?: return emptyList()
        return display.supportedModes
            .map {
                DisplayModeInfo(
                    modeId = it.modeId,
                    width = it.physicalWidth,
                    height = it.physicalHeight,
                    refreshRate = it.refreshRate
                )
            }
            .sortedByDescending { it.refreshRate }
    }

    fun getActiveMode(): DisplayModeInfo? {
        val mode = getCurrentDisplay()?.mode ?: return null
        return DisplayModeInfo(
            modeId = mode.modeId,
            width = mode.physicalWidth,
            height = mode.physicalHeight,
            refreshRate = mode.refreshRate
        )
    }

    fun setPreferredDisplayMode(modeId: Int) {
        val attrs = activity.window.attributes
        attrs.preferredDisplayModeId = modeId
        activity.window.attributes = attrs
    }

    fun getRotationDegrees(): Int {
        return when (getCurrentDisplay()?.rotation) {
            Surface.ROTATION_90 -> 90
            Surface.ROTATION_180 -> 180
            Surface.ROTATION_270 -> 270
            else -> 0
        }
    }
}
