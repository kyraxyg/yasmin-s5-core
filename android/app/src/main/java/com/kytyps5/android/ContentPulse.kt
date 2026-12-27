package com.kytyps5.android

import android.content.Context
import android.graphics.Canvas
import android.view.View

/**
 * Tells Android that the screen content changes while a game runs.
 *
 * The game draws into a SurfaceView, so the activity's own window gets no new frames. AYN's OLED
 * protection (CollectWindowContentFrameStatsUtils) looks at that window: it takes a moving game for a
 * still picture and covers it with its pixel refresh every few seconds. This view redraws two nearly
 * transparent pixels when the emulator reports new frames. A game that stops drawing stops the pulse,
 * so the protection still works for a picture that really stands still.
 */
class ContentPulse(context: Context) : View(context) {
    private val gate = Gate()
    private var odd = false

    init {
        importantForAccessibility = IMPORTANT_FOR_ACCESSIBILITY_NO
        isClickable = false
        isFocusable = false
    }

    /** [status]: the emulator's title, which holds its frame counter. */
    fun onStatus(status: CharSequence?, nowMs: Long) {
        if (!gate.pulse(status?.toString(), nowMs)) return
        odd = !odd
        invalidate()
    }

    override fun onDraw(canvas: Canvas) {
        // Alpha 1 of 255: not visible, but a real change, so the window gets a new buffer.
        canvas.drawColor(if (odd) 0x01000000 else 0x01010101)
    }

    /** At most one pulse per [everyMs], and only for a status that differs from the last pulse's. */
    class Gate(private val everyMs: Long = 1500) {
        private var last: String? = null
        private var lastMs = 0L

        fun pulse(status: String?, nowMs: Long): Boolean {
            if (status.isNullOrEmpty() || status == last) return false
            if (last != null && nowMs - lastMs < everyMs) return false
            last = status
            lastMs = nowMs
            return true
        }
    }
}
