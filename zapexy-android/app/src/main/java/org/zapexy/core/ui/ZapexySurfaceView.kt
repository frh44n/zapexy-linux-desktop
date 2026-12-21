package org.zapexy.core.ui

import android.content.Context
import android.os.Build
import android.util.AttributeSet
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import org.zapexy.core.nativebridge.NativeDisplayEngine

class ZapexySurfaceView @JvmOverloads constructor(
    context: Context,
    attrs: AttributeSet? = null,
    defStyleAttr: Int = 0
) : SurfaceView(context, attrs, defStyleAttr), SurfaceHolder.Callback {

    var engine: NativeDisplayEngine? = null
    var onSurfaceSizeUpdated: ((Int, Int) -> Unit)? = null

    private var surfaceCreatedSent = false
    private var requestedFrameRateHz: Float = 0f

    init {
        holder.addCallback(this)
        isFocusable = true
        isFocusableInTouchMode = true
    }

    fun applyRequestedFrameRate(hz: Float) {
        requestedFrameRateHz = hz
        val s = holder.surface
        if (s != null && s.isValid && hz > 0f) {
            applyFrameRateToSurface(s, hz)
        }
    }

    private fun applyFrameRateToSurface(surface: Surface, hz: Float) {
        try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                surface.setFrameRate(
                    hz,
                    Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE,
                    Surface.CHANGE_FRAME_RATE_ALWAYS
                )
            } else if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                surface.setFrameRate(
                    hz,
                    Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE
                )
            }
        } catch (_: Throwable) {
            // Some vendor surfaces ignore setFrameRate when invalidated concurrently
        }
    }

    override fun surfaceCreated(holder: SurfaceHolder) {
        val frame = holder.surfaceFrame
        if (requestedFrameRateHz > 0f && holder.surface.isValid) {
            applyFrameRateToSurface(holder.surface, requestedFrameRateHz)
        }
        if (frame.width() > 0 && frame.height() > 0) {
            engine?.onSurfaceCreated(holder.surface, frame.width(), frame.height())
            surfaceCreatedSent = true
            onSurfaceSizeUpdated?.invoke(frame.width(), frame.height())
        } else {
            surfaceCreatedSent = false
        }
    }

    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
        if (width <= 0 || height <= 0) return
        if (requestedFrameRateHz > 0f && holder.surface.isValid) {
            applyFrameRateToSurface(holder.surface, requestedFrameRateHz)
        }
        if (!surfaceCreatedSent) {
            engine?.onSurfaceCreated(holder.surface, width, height)
            surfaceCreatedSent = true
        } else {
            engine?.onSurfaceChanged(width, height)
        }
        onSurfaceSizeUpdated?.invoke(width, height)
    }

    override fun surfaceDestroyed(holder: SurfaceHolder) {
        engine?.onSurfaceDestroyed()
        surfaceCreatedSent = false
    }
}
