package com.kytyps5.android

import android.app.Activity
import android.content.res.ColorStateList
import android.os.Handler
import android.os.Looper
import android.view.Gravity
import android.view.View
import android.widget.FrameLayout
import android.widget.ProgressBar

/** Covers the emulator surface while shaders are prepared: progress and a button to stop. */
class ShaderPreparationView(private val activity: Activity) {
    private val ui = YasminUi(activity)
    private val handler = Handler(Looper.getMainLooper())
    private val status = ui.dim(activity.tr("Starting…"))
    private val bar = ProgressBar(activity, null, android.R.attr.progressBarStyleHorizontal).apply {
        max = 100
        isIndeterminate = true
        progressTintList = ColorStateList.valueOf(Palette.ACCENT)
        indeterminateTintList = ColorStateList.valueOf(Palette.ACCENT)
        progressBackgroundTintList = ColorStateList.valueOf(Palette.LINE)
    }
    private var stopping = false
    private val stop = ui.button(activity.tr("Stop")) { requestStop() }

    val view: View = FrameLayout(activity).apply {
        setBackgroundColor(Palette.CANVAS)
        isClickable = true // no touches for the emulator below
        addView(ui.panel(activity.tr("Prepare shaders"),
            ui.dim(activity.tr("The game does not start. You can stop at any time; finished work is kept.")),
            bar, status, ui.flow(stop)),
            FrameLayout.LayoutParams(ui.dp(520), -2, Gravity.CENTER))
    }

    private val poll = object : Runnable {
        override fun run() {
            refresh()
            handler.postDelayed(this, 250)
        }
    }

    fun start() {
        handler.removeCallbacks(poll)
        poll.run()
        stop.requestFocus()
    }

    fun pause() = handler.removeCallbacks(poll)

    fun requestStop() {
        if (stopping) return
        stopping = true
        ui.enable(stop, false)
        status.text = activity.tr("Finishing the current step…")
        ShaderPreparation.requestStop(activity)
    }

    private fun refresh() {
        val progress = ShaderPreparation.read(activity) ?: return
        bar.isIndeterminate = false
        bar.progress = progress.percent
        if (stopping) return
        status.text = when (progress.state) {
            ShaderPreparation.State.PROGRAMS ->
                activity.tr("Step 1 of 2 · shaders %1\$s / %2\$s", progress.done, progress.total)
            ShaderPreparation.State.PIPELINES ->
                activity.tr("Step 2 of 2 · pipelines %1\$s / %2\$s", progress.done, progress.total)
            else -> return
        }
    }
}
