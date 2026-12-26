package com.kytyps5.android.debug

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import com.kytyps5.android.GameLibrary
import com.kytyps5.android.LauncherSettings
import com.kytyps5.android.ScanResult
import com.kytyps5.android.StorageVolumes
import java.io.File

/**
 * Debug control for `adb shell am broadcast` (see tools/yasmin-adb.sh). The manifest requires
 * android.permission.DUMP from the sender: adb's shell has it, other installed apps cannot get it.
 */
class DebugReceiver : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent) {
        val command = DebugCommand.parse(intent.getStringExtra("cmd"), intent.getStringExtra("value"))
        val pending = goAsync()
        Thread({
            try {
                pending.resultData = run(context.applicationContext, command)
                pending.resultCode = if (command is DebugCommand.Invalid) 2 else 0
            } catch (e: Exception) {
                pending.resultData = "error: ${e.message ?: e.javaClass.simpleName}"
                pending.resultCode = 1
            } finally {
                pending.finish()
            }
        }, "YasminDebugCommand").start()
    }

    private fun run(context: Context, command: DebugCommand): String = when (command) {
        is DebugCommand.Status -> status(context)
        is DebugCommand.Games -> games(context)
        is DebugCommand.Export -> "zip=" + DebugSession.export(context).path
        is DebugCommand.SetLevel -> {
            DebugSession.setLevel(context, command.level)
            "level=${command.level.storageValue} (from the next game start)"
        }
        is DebugCommand.Shaders -> {
            DebugSession.setDumpShaders(context, command.on)
            "shaders=${command.on} (from the next game start, needs a debug level)"
        }
        is DebugCommand.Live -> {
            DebugSession.setLive(context, command.text)
            "live=" + command.text.trim().replace('\n', ';')
        }
        is DebugCommand.Overrides -> {
            DebugSession.setOverrides(context, command.lines)
            "env=" + command.lines.joinToString(";") + " (from the next game start, needs a debug level)"
        }
        is DebugCommand.Invalid -> "error: ${command.reason}"
    }

    private fun status(context: Context): String {
        val config = DebugSession.config(context)
        return listOf(
            "version=" + context.packageManager.getPackageInfo(context.packageName, 0).versionName,
            "level=" + config.level.storageValue,
            "shaders=" + config.dumpShaders,
            "live=" + DebugSession.live(context).replace('\n', ';'),
            "test_settings=" + DebugSession.testSettings(context).replace('\n', ';'),
            "env=" + config.overrides.joinToString(";"),
            "folder=" + DebugSession.folder(context).path,
            "games=" + LauncherSettings(context).gamesRoot,
        ).joinToString("\n")
    }

    private fun games(context: Context): String {
        val settings = LauncherSettings(context)
        val volumes = StorageVolumes.list(context).map { it.root }
        return when (val result = GameLibrary.scan(File(settings.gamesRoot), StorageVolumes.extraRoots(volumes, settings.gamesRoot))) {
            is ScanResult.Failure -> "error: ${result.message}"
            is ScanResult.Found -> result.games.joinToString("\n") { "${it.titleId ?: "-"}\t${it.title}\t${it.path}" }
                .ifEmpty { "no games in ${settings.gamesRoot}" }
        }
    }
}
