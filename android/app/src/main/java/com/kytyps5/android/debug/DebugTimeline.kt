package com.kytyps5.android.debug

import android.content.Context
import android.os.Handler
import android.os.HandlerThread
import android.os.PowerManager
import android.os.SystemClock
import android.util.Log
import com.kytyps5.android.hud.FrameStats
import com.kytyps5.android.hud.HudMode
import com.kytyps5.android.hud.HudSample
import com.kytyps5.android.hud.HudSampler
import java.io.File
import java.io.IOException
import java.util.Locale

/** One line of timeline.csv: what the phone did in one second. Empty fields were not readable. */
object TimelineFormat {
    const val HEADER = "wall_ms,fps,frame,gpu_pct,cpu_pct,app_cpu_pct,ram_free_mb,swap_used_mb,rss_mb,battery_c,thermal_status,note"

    fun line(wallMs: Long, sample: HudSample, thermalStatus: Int?, note: String = ""): String = listOf(
        wallMs, sample.frames?.fps?.let { String.format(Locale.US, "%.1f", it) }, sample.frames?.frame,
        sample.gpuLoadPercent, sample.cpuLoadPercent, sample.appCpuLoadPercent,
        sample.memory?.let { it.availableKb / 1024 }, sample.memory?.let { it.swapUsedKb / 1024 },
        sample.appRssMiB, sample.batteryTempC?.let { String.format(Locale.US, "%.1f", it) }, thermalStatus,
        note.replace(',', ' ').replace('\n', ' '),
    ).joinToString(",") { it?.toString().orEmpty() }
}

/** What the launcher shows about a finished debug session. */
data class SessionSummary(
    val seconds: Long, val averageFps: Double?, val lowFps: Double?, val maxTempC: Double?, val gpuLost: Boolean,
) {
    companion object {
        /** [timeline] is timeline.csv, [logTail] the end of the log. Null without a single sample. */
        fun of(timeline: String, logTail: String): SessionSummary? {
            val rows = timeline.lineSequence().drop(1).map { it.split(',') }.filter { it.size >= 12 }.toList()
            val times = rows.mapNotNull { it[0].toLongOrNull() }
            if (times.isEmpty()) return null
            val fps = rows.filter { it[11].isEmpty() }.mapNotNull { it[1].toDoubleOrNull() }.sorted()
            return SessionSummary(
                (times.last() - times.first()) / 1000,
                fps.takeIf { it.isNotEmpty() }?.average(),
                // The slowest twentieth, not a single hitch.
                fps.getOrNull(fps.size / 20),
                rows.mapNotNull { it[9].toDoubleOrNull() }.maxOrNull(),
                "GPU fatal: GPU device lost" in logTail,
            )
        }
    }
}

/** Appends a sample a second to timeline.csv while a debug session runs. */
class DebugTimeline(context: Context, private val file: File) {
    private val sampler = HudSampler(context)
    private val power = context.getSystemService(PowerManager::class.java)
    private var thread: HandlerThread? = null
    private var handler: Handler? = null

    @Volatile private var frames: FrameStats? = null
    @Volatile private var framesAt = 0L

    init {
        write(TimelineFormat.HEADER, append = false)
    }

    fun onTitle(title: CharSequence?) {
        FrameStats.fromTitle(title)?.let {
            frames = it
            framesAt = SystemClock.elapsedRealtime()
        }
    }

    fun start() {
        if (thread != null) return
        val started = HandlerThread("YasminTimeline").apply { start() }
        thread = started
        handler = Handler(started.looper).also { queue ->
            queue.post(object : Runnable {
                override fun run() {
                    record("")
                    queue.postDelayed(this, 1000)
                }
            })
            queue.post { sampler.reset() }
        }
    }

    fun stop() {
        note("pause")
        thread?.quitSafely()
        thread = null
        handler = null
    }

    fun note(text: String) {
        handler?.post { record(text) }
    }

    private fun record(note: String) {
        val current = frames.takeIf { SystemClock.elapsedRealtime() - framesAt < 3000 }
        write(TimelineFormat.line(System.currentTimeMillis(), sampler.sample(HudMode.FULL, current),
            power?.currentThermalStatus, note))
    }

    // Opened for each line: the process can be killed at any moment.
    private fun write(line: String, append: Boolean = true) {
        try {
            if (append) file.appendText(line + "\n") else file.writeText(line + "\n")
        } catch (e: IOException) {
            Log.w("YasminDebug", "Timeline not written", e)
        }
    }
}
