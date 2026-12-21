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

    override fun onTouchEvent(event: android.view.MotionEvent): Boolean {
        val eng = engine ?: return super.onTouchEvent(event)
        val actionMasked = event.actionMasked
        val actionIdx = event.actionIndex
        val t = event.eventTime

        if (event.isFromSource(android.view.InputDevice.SOURCE_MOUSE)) {
            when (actionMasked) {
                android.view.MotionEvent.ACTION_DOWN -> eng.sendPointerEvent(1, event.x, event.y, 0x110, t)
                android.view.MotionEvent.ACTION_UP -> eng.sendPointerEvent(2, event.x, event.y, 0x110, t)
                android.view.MotionEvent.ACTION_MOVE -> eng.sendPointerEvent(0, event.x, event.y, 0, t)
            }
            return true
        }

        when (actionMasked) {
            android.view.MotionEvent.ACTION_DOWN,
            android.view.MotionEvent.ACTION_POINTER_DOWN,
            android.view.MotionEvent.ACTION_UP,
            android.view.MotionEvent.ACTION_POINTER_UP -> {
                val id = event.getPointerId(actionIdx)
                eng.sendTouchEvent(actionMasked, id, event.getX(actionIdx), event.getY(actionIdx), t)
            }
            android.view.MotionEvent.ACTION_MOVE -> {
                for (i in 0 until event.pointerCount) {
                    eng.sendTouchEvent(actionMasked, event.getPointerId(i), event.getX(i), event.getY(i), t)
                }
            }
            android.view.MotionEvent.ACTION_CANCEL -> {
                eng.sendTouchEvent(actionMasked, 0, 0f, 0f, t)
            }
        }
        return true
    }

    override fun onGenericMotionEvent(event: android.view.MotionEvent): Boolean {
        val eng = engine ?: return super.onGenericMotionEvent(event)
        if (event.actionMasked == android.view.MotionEvent.ACTION_HOVER_MOVE) {
            eng.sendPointerEvent(0, event.x, event.y, 0, event.eventTime)
            return true
        }
        if (event.actionMasked == android.view.MotionEvent.ACTION_SCROLL) {
            val vScroll = event.getAxisValue(android.view.MotionEvent.AXIS_VSCROLL)
            eng.sendPointerEvent(3, event.x, event.y, 0, event.eventTime, -vScroll * 15f)
            return true
        }
        return super.onGenericMotionEvent(event)
    }

    override fun onKeyDown(keyCode: Int, event: android.view.KeyEvent): Boolean {
        engine?.sendKeyEvent(0, event.scanCode.takeIf { it > 0 } ?: keyCode, event.eventTime)
        return super.onKeyDown(keyCode, event)
    }

    override fun onKeyUp(keyCode: Int, event: android.view.KeyEvent): Boolean {
        engine?.sendKeyEvent(1, event.scanCode.takeIf { it > 0 } ?: keyCode, event.eventTime)
        return super.onKeyUp(keyCode, event)
    }
}
