package com.kytyps5.android.hud

import android.content.Context
import com.kytyps5.android.Palette
import com.kytyps5.android.R
import com.kytyps5.android.tr
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.os.Handler
import android.os.HandlerThread
import android.os.Looper
import android.os.SystemClock
import android.util.Log
import android.widget.TextView
import android.widget.LinearLayout
import android.view.Gravity
import android.view.View
import android.text.TextUtils

/**
 * Toggleable performance overlay. FPS/frame time come from the emulator's window title (pushed by
 * [onTitle]); temperatures, GPU load, RAM and battery are sampled once a second on a background
 * thread and shown only when the device exposes them.
 */
class PerformanceHud(context: Context) {
    private val sampler = HudSampler(context)
    private val main = Handler(Looper.getMainLooper())
    private var thread: HandlerThread? = null
    private var background: Handler? = null

    @Volatile
    private var mode: HudMode = HudMode.COMPACT

    @Volatile
    private var frames: FrameStats? = null

    @Volatile
    private var framesAtMs = 0L

    private val d = context.resources.displayMetrics.density
    private fun dp(value: Int) = (value * d).toInt().coerceAtLeast(1)
    private val font = Typeface.create(context.resources.getFont(R.font.yasmin_body), Typeface.BOLD)
    private val compactValues = mutableListOf<TextView>()
    private val compactRow = LinearLayout(context).apply {
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        listOf("FPS" to 26, "GPU" to 30, "TEMP" to 31, "RAM GB" to 52).forEachIndexed { index, (name, width) ->
            if (index > 0) addView(View(context).apply {
                setBackgroundColor(Palette.LINE)
            }, LinearLayout.LayoutParams(dp(1), dp(17)))
            val value = TextView(context).apply {
                gravity = Gravity.CENTER
                includeFontPadding = false
                typeface = font
                textSize = if (index == 0) 14f else 11f
                setTextColor(if (index == 0) Palette.ACCENT else Palette.PRIMARY)
                setSingleLine(true)
                ellipsize = TextUtils.TruncateAt.END
                text = "--"
            }
            compactValues += value
            addView(LinearLayout(context).apply {
                orientation = LinearLayout.VERTICAL
                gravity = Gravity.CENTER
                addView(TextView(context).apply {
                    text = name
                    textSize = 8f
                    includeFontPadding = false
                    gravity = Gravity.CENTER
                    setTextColor(Palette.SECONDARY)
                    typeface = font
                    letterSpacing = 0.04f
                    setSingleLine(true)
                }, LinearLayout.LayoutParams(-1,-2))
                addView(value, LinearLayout.LayoutParams(-1,-2))
            }, LinearLayout.LayoutParams(dp(width),-2))
        }
    }
    private val fullLabels = mutableListOf<TextView>()
    private val fullValues = mutableListOf<TextView>()
    private val fullPanel = LinearLayout(context).apply {
        orientation = LinearLayout.VERTICAL
        gravity = Gravity.CENTER
        visibility = View.GONE
        val widths = listOf(36, 54, 54, 43, 54, 64, 58, 66, 49)
        val metrics = HudFormatter.fullMetrics(HudSample())
        // One unobtrusive strip on wide landscape screens; two fixed rows on
        // narrower displays. All values and their units have their own cells.
        val groups = if (context.resources.configuration.screenWidthDp >= 600)
            listOf(metrics.indices.toList()) else listOf((0..4).toList(), (5..8).toList())
        groups.forEachIndexed { rowIndex, indices ->
            if (rowIndex > 0) addView(View(context).apply {
                setBackgroundColor(Palette.LINE)
            }, LinearLayout.LayoutParams(-1, dp(1)).apply { topMargin = dp(3); bottomMargin = dp(3) })
            addView(LinearLayout(context).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
                indices.forEachIndexed { indexInRow, index ->
                    if (indexInRow > 0) addView(View(context).apply {
                        setBackgroundColor(Palette.LINE)
                    }, LinearLayout.LayoutParams(dp(1), dp(24)))
                    val label = TextView(context).apply {
                        text = context.tr(metrics[index].label)
                        textSize = 8.5f
                        gravity = Gravity.CENTER
                        includeFontPadding = false
                        setSingleLine(true)
                        setTextColor(Palette.SECONDARY)
                    }
                    val value = TextView(context).apply {
                        text = metrics[index].value
                        textSize = if (index == 0) 15f else 12f
                        gravity = Gravity.CENTER
                        includeFontPadding = false
                        typeface = font
                        setSingleLine(true)
                        setTextColor(if (index == 0) Palette.ACCENT else Palette.PRIMARY)
                    }
                    fullLabels += label
                    fullValues += value
                    addView(LinearLayout(context).apply {
                        orientation = LinearLayout.VERTICAL
                        gravity = Gravity.CENTER
                        minimumWidth = dp(widths[index])
                        setPadding(dp(3), 0, dp(3), 0)
                        addView(label, LinearLayout.LayoutParams(-1, -2))
                        addView(value, LinearLayout.LayoutParams(-1, -2))
                    }, LinearLayout.LayoutParams(dp(widths[index]), -2))
                }
            }, LinearLayout.LayoutParams(-2, -2))
        }
    }
    private val measurements = TextView(context).apply {
        typeface = font
        textSize = 10f
        setTextColor(Palette.PRIMARY)
        includeFontPadding = false
        setLineSpacing(0f, 1f)
        maxWidth = dp(235)
        text = "FPS --"
        visibility = View.GONE
    }
    val view: LinearLayout = LinearLayout(context).apply {
        orientation = LinearLayout.VERTICAL
        gravity = Gravity.CENTER
        setPadding(dp(4), dp(3), dp(4), dp(3))
        background = GradientDrawable().apply {
            setColor(Color.argb(215, 9, 26, 21))
            cornerRadius = dp(7).toFloat()
            setStroke(dp(1), Palette.LINE)
        }
        addView(compactRow)
        addView(fullPanel)
        addView(measurements)
        contentDescription = context.tr("HUD de desempenho. Arraste para mover.")
        isClickable = true
        isFocusable = true
    }

    private fun render(sample: HudSample, activeMode: HudMode) {
        val compact = activeMode == HudMode.COMPACT
        compactRow.visibility = if (compact) View.VISIBLE else View.GONE
        fullPanel.visibility = if (activeMode == HudMode.FULL) View.VISIBLE else View.GONE
        measurements.visibility = if (activeMode == HudMode.MINIMAL) View.VISIBLE else View.GONE
        if (compact) {
            HudFormatter.compactValues(sample).forEachIndexed { i, value ->
                if (compactValues[i].text.toString() != value) compactValues[i].text = value
            }
        } else if (activeMode == HudMode.FULL) {
            HudFormatter.fullMetrics(sample).forEachIndexed { i, metric ->
                val label = view.context.tr(metric.label)
                if (fullLabels[i].text.toString() != label) fullLabels[i].text = label
                if (fullValues[i].text.toString() != metric.value) fullValues[i].text = metric.value
            }
        } else {
            val formatted = HudFormatter.lines(sample, HudMode.MINIMAL).single()
            if (measurements.text.toString() != formatted) measurements.text = formatted
        }
    }

    /** Changes the visual density without restarting the GPU or the emulator. */
    fun setMode(next: HudMode) {
        mode = next
        main.post {
            measurements.textSize = if (next == HudMode.MINIMAL) 14f else 10f
            render(HudSample(frames = frames), next)
        }
    }

    val isRunning: Boolean get() = thread != null

    fun onTitle(title: CharSequence?) {
        FrameStats.fromTitle(title)?.let {
            frames = it
            framesAtMs = SystemClock.elapsedRealtime()
        }
    }

    fun start() {
        if (thread != null) return
        val t = HandlerThread("YasminHud").apply { start() }
        thread = t
        background = Handler(t.looper).also { handler ->
            handler.post {
                sampler.reset()
                Log.i(TAG, "HUD sensors: ${sampler.describe()}")
            }
            handler.post(object : Runnable {
                override fun run() {
                    val activeMode = mode
                    // The title stops updating while the emulator is paused or stalled: show "FPS --" then.
                    val snapshot = sampler.sample(activeMode,
                        frames.takeIf { SystemClock.elapsedRealtime() - framesAtMs < STALE_FPS_MS })
                    main.post { if (mode == activeMode) render(snapshot, activeMode) }
                    handler.postDelayed(this, INTERVAL_MS)
                }
            })
        }
    }

    fun stop() {
        thread?.quitSafely()
        thread = null
        background = null
    }

    private companion object {
        const val TAG = "YasminHud"
        const val INTERVAL_MS = 1000L
        const val STALE_FPS_MS = 3000L
    }
}
