package com.kytyps5.android.debug

import android.content.Context
import android.net.Uri
import android.os.Environment
import android.os.Process
import android.util.Log
import com.kytyps5.android.Diagnostics
import java.io.File
import java.io.IOException
import java.io.RandomAccessFile

/**
 * Debug settings and the folder their output goes to: /sdcard/YasminS5/debug when the launcher has
 * all-files access (visible in a file manager and to adb), else the app's folder under Android/data.
 */
object DebugSession {
    private const val TAG = "YasminDebug"
    private const val PREFS = "kytyps5_launcher"
    private const val KEY_LEVEL = "debug_level"
    private const val KEY_SHADERS = "debug_dump_shaders"
    private const val KEY_PENDING = "debug_export_pending"
    private const val LIVE_FILE = "_live.txt"
    private const val KEY_KNOBS = "debug_test_settings"
    private const val KEY_OVERRIDES = "debug_start_overrides"
    private const val KEEP_ZIPS = 5
    private const val TAIL_BYTES = 512 * 1024L

    private var logcat: java.lang.Process? = null

    private fun prefs(context: Context) = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)

    fun config(context: Context) = DebugConfig(
        DebugLevel.fromStorage(prefs(context).getString(KEY_LEVEL, null)) ?: DebugLevel.OFF,
        prefs(context).getBoolean(KEY_SHADERS, false),
        prefs(context).getString(KEY_OVERRIDES, "").orEmpty().lines().filter { it.isNotEmpty() },
    )

    fun setOverrides(context: Context, lines: List<String>) {
        prefs(context).edit().putString(KEY_OVERRIDES, lines.joinToString("\n")).commit()
    }

    // commit(): the process may be killed right after an adb command.
    fun setLevel(context: Context, level: DebugLevel) {
        prefs(context).edit().putString(KEY_LEVEL, level.storageValue).commit()
    }

    fun setDumpShaders(context: Context, on: Boolean) {
        prefs(context).edit().putBoolean(KEY_SHADERS, on).commit()
    }

    /** Live knobs that every debug session starts with; empty for none. */
    fun testSettings(context: Context): String = prefs(context).getString(KEY_KNOBS, "").orEmpty()

    fun setTestSettings(context: Context, text: String) {
        prefs(context).edit().putString(KEY_KNOBS, text.trim().take(DebugCommand.MAX_LIVE)).commit()
    }

    fun folder(context: Context): File {
        val shared = File(Environment.getExternalStorageDirectory(), "YasminS5/debug")
        if (Environment.isExternalStorageManager() && (shared.isDirectory || shared.mkdirs())) return shared
        return File(context.getExternalFilesDir(null) ?: context.filesDir, "debug").apply { mkdirs() }
    }

    fun shaderFolder(context: Context) = File(folder(context), "shaders")

    /** Text of the live knob file; the running game reads it once a second. */
    fun setLive(context: Context, text: String) = File(context.filesDir, LIVE_FILE).writeText(text)
    fun live(context: Context): String =
        runCatching { File(context.filesDir, LIVE_FILE).readText().trim() }.getOrDefault("")

    /** Called before the emulator loads: starts copying this process' logcat to live.log. */
    fun onGameStart(context: Context, config: DebugConfig, args: Array<String>): DebugTimeline? {
        logcat?.destroy()
        logcat = null
        // A knob set for the previous game must not silently change this one.
        File(context.filesDir, LIVE_FILE).delete()
        if (!config.active) return null
        try {
            val dir = folder(context)
            val knobs = testSettings(context)
            if (knobs.isNotEmpty()) setLive(context, DebugCommand.knobs(knobs))
            marks(context).forEach { it.delete() }
            if (config.dumpShaders) shaderFolder(context).mkdirs()
            File(dir, "live.log").let { log ->
                if (log.isFile) log.renameTo(File(dir, "previous-live.log").also { it.delete() })
            }
            File(dir, "session.txt").writeText(
                "level=${config.level.storageValue}\nshaders=${config.dumpShaders}\nstarted=${java.util.Date()}\n" +
                    "pid=${Process.myPid()}\ntest_settings=${knobs.replace('\n', ';')}\noverrides=${config.overrides.joinToString(";")}\nenv=${config.env().joinToString(" ")}\nargs:\n" + args.joinToString("\n") + "\n")
            // An app may read its own log lines without any permission.
            logcat = ProcessBuilder("logcat", "-v", "threadtime", "--pid=${Process.myPid()}",
                "-f", File(dir, "live.log").path, "-r", "32768", "-n", "2").redirectErrorStream(true).start()
            prefs(context).edit().putBoolean(KEY_PENDING, true).commit()
            Log.i(TAG, "Debug level ${config.level.storageValue}, output in ${dir.path}")
            return DebugTimeline(context, timeline(context))
        } catch (e: IOException) {
            Log.e(TAG, "Debug output unavailable", e)
        }
        return null
    }

    fun timeline(context: Context) = File(folder(context), "timeline.csv")

    /** Pictures of the moments the player marked, oldest first. */
    fun marks(context: Context): List<File> = folder(context)
        .listFiles { file -> file.name.matches(Regex("mark-[0-9]+\\.jpg")) }.orEmpty().sortedBy { it.lastModified() }

    fun summary(context: Context): SessionSummary? = runCatching {
        val tail = File(folder(context), "live.log").takeIf { it.isFile }?.let { log ->
            RandomAccessFile(log, "r").use {
                it.seek((it.length() - TAIL_BYTES).coerceAtLeast(0))
                ByteArray((it.length() - it.filePointer).toInt()).also(it::readFully).toString(Charsets.UTF_8)
            }
        }.orEmpty()
        SessionSummary.of(timeline(context).readText(), tail)
    }.getOrNull()

    /** True once after a debug session, so the launcher saves its report without being asked. */
    fun takePendingExport(context: Context): Boolean {
        if (!prefs(context).getBoolean(KEY_PENDING, false)) return false
        prefs(context).edit().putBoolean(KEY_PENDING, false).commit()
        return true
    }

    /** Writes the full diagnostics zip to the debug folder and keeps the newest few. */
    @Synchronized
    fun export(context: Context): File {
        val dir = folder(context)
        val zip = File(dir, Diagnostics.suggestedFileName())
        Diagnostics.export(context, Uri.fromFile(zip))
        dir.listFiles { file -> file.name.startsWith("YasminS5-diagnostics-") && file.extension == "zip" }
            .orEmpty().sortedByDescending { it.name }.drop(KEEP_ZIPS).forEach { it.delete() }
        return zip
    }
}
