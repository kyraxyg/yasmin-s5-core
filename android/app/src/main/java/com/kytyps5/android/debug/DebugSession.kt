package com.kytyps5.android.debug

import android.content.Context
import android.net.Uri
import android.os.Environment
import android.os.Process
import android.util.Log
import com.kytyps5.android.Diagnostics
import java.io.File
import java.io.IOException

/**
 * Debug settings and the folder their output goes to: /sdcard/KytyPS5Plus/debug when the launcher has
 * all-files access (visible in a file manager and to adb), else the app's folder under Android/data.
 */
object DebugSession {
    private const val TAG = "KytyDebug"
    private const val PREFS = "kytyps5_launcher"
    private const val KEY_LEVEL = "debug_level"
    private const val KEY_SHADERS = "debug_dump_shaders"
    private const val KEY_PENDING = "debug_export_pending"
    private const val LIVE_FILE = "_live.txt"
    private const val KEEP_ZIPS = 5

    private var logcat: java.lang.Process? = null

    private fun prefs(context: Context) = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)

    fun config(context: Context) = DebugConfig(
        DebugLevel.fromStorage(prefs(context).getString(KEY_LEVEL, null)) ?: DebugLevel.OFF,
        prefs(context).getBoolean(KEY_SHADERS, false),
    )

    // commit(): the process may be killed right after an adb command.
    fun setLevel(context: Context, level: DebugLevel) {
        prefs(context).edit().putString(KEY_LEVEL, level.storageValue).commit()
    }

    fun setDumpShaders(context: Context, on: Boolean) {
        prefs(context).edit().putBoolean(KEY_SHADERS, on).commit()
    }

    fun folder(context: Context): File {
        val shared = File(Environment.getExternalStorageDirectory(), "KytyPS5Plus/debug")
        if (Environment.isExternalStorageManager() && (shared.isDirectory || shared.mkdirs())) return shared
        return File(context.getExternalFilesDir(null) ?: context.filesDir, "debug").apply { mkdirs() }
    }

    fun shaderFolder(context: Context) = File(folder(context), "shaders")

    /** Text of the live knob file; the running game reads it once a second. */
    fun setLive(context: Context, text: String) = File(context.filesDir, LIVE_FILE).writeText(text)
    fun live(context: Context): String =
        runCatching { File(context.filesDir, LIVE_FILE).readText().trim() }.getOrDefault("")

    /** Called before the emulator loads: starts copying this process' logcat to live.log. */
    fun onGameStart(context: Context, config: DebugConfig, args: Array<String>) {
        logcat?.destroy()
        logcat = null
        // A knob set for the previous game must not silently change this one.
        File(context.filesDir, LIVE_FILE).delete()
        if (!config.active) return
        try {
            val dir = folder(context)
            if (config.dumpShaders) shaderFolder(context).mkdirs()
            File(dir, "live.log").let { log ->
                if (log.isFile) log.renameTo(File(dir, "previous-live.log").also { it.delete() })
            }
            File(dir, "session.txt").writeText(
                "level=${config.level.storageValue}\nshaders=${config.dumpShaders}\nstarted=${java.util.Date()}\n" +
                    "pid=${Process.myPid()}\nenv=${config.env().joinToString(" ")}\nargs:\n" + args.joinToString("\n") + "\n")
            // An app may read its own log lines without any permission.
            logcat = ProcessBuilder("logcat", "-v", "threadtime", "--pid=${Process.myPid()}",
                "-f", File(dir, "live.log").path, "-r", "32768", "-n", "2").redirectErrorStream(true).start()
            prefs(context).edit().putBoolean(KEY_PENDING, true).commit()
            Log.i(TAG, "Debug level ${config.level.storageValue}, output in ${dir.path}")
        } catch (e: IOException) {
            Log.e(TAG, "Debug output unavailable", e)
        }
    }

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
        dir.listFiles { file -> file.name.startsWith("KytyPS5-Plus-diagnostics-") && file.extension == "zip" }
            .orEmpty().sortedByDescending { it.name }.drop(KEEP_ZIPS).forEach { it.delete() }
        return zip
    }
}
