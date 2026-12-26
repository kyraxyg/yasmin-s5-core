package com.kytyps5.android

import android.app.AlertDialog
import android.graphics.Bitmap
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.util.Log
import android.view.MotionEvent
import android.view.PixelCopy
import android.view.ViewGroup
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.WindowManager
import com.kytyps5.android.debug.DebugConfig
import com.kytyps5.android.debug.DebugLevel
import com.kytyps5.android.debug.DebugSession
import com.kytyps5.android.debug.DebugTimeline
import com.kytyps5.android.presets.GamePresets
import com.kytyps5.android.hud.HudMode
import com.kytyps5.android.presets.PresetLaunchArgs
import org.libsdl.app.SDLActivity

/**
 * Fullscreen, landscape host for the emulator. SDL3 owns the surface, input and the
 * native main thread; this class only supplies the library name and command-line arguments.
 */
class GameActivity : SDLActivity() {
    override fun attachBaseContext(newBase: android.content.Context) {
        super.attachBaseContext(LauncherLocale.wrap(newBase))
    }

    // SDL may request a different orientation after the surface is created.
    // Keep launcher and game in one fixed landscape orientation throughout boot.
    override fun setRequestedOrientation(requestedOrientation: Int) {
        super.setRequestedOrientation(android.content.pm.ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE)
    }


    private var overlays: GameOverlays? = null

    /** "Prepare shaders": the emulator translates shaders and exits; no game is running. */
    private val preparing: Boolean get() = intent?.getBooleanExtra(LaunchArgs.EXTRA_PREPARE_SHADERS, false) == true
    private var preparation: ShaderPreparationView? = null
    private var menuSwipeConsumed = false
    override fun dispatchTouchEvent(event: MotionEvent): Boolean {
        if (overlays?.consumeMenuSwipe(event) == true) {
            if (!menuSwipeConsumed) {
                val cancel = MotionEvent.obtain(event)
                cancel.action = MotionEvent.ACTION_CANCEL
                super.dispatchTouchEvent(cancel)
                cancel.recycle()
            }
            menuSwipeConsumed = event.actionMasked != MotionEvent.ACTION_UP && event.actionMasked != MotionEvent.ACTION_CANCEL
            return true
        }
        menuSwipeConsumed = false
        return super.dispatchTouchEvent(event)
    }

    /** Launch options of the title's presets that are on (set in onCreate, before SDL asks for the arguments). */
    private var presetLaunch = PresetLaunchArgs.Plan(emptyList(), emptyList())

    /** Debug level of this run (set with presetLaunch). OFF changes nothing. */
    private var debug = DebugConfig()

    /** Second-by-second record of a debug session; null when debugging is off. */
    private var timeline: DebugTimeline? = null
    private var marks = 0

    /** SDL loads these in order in onCreate: shared SDL3 first, then the emulator. */
    override fun getLibraries(): Array<String> = arrayOf("SDL3", "main")

    /**
     * Command line for the emulator, placed on the launching Intent by MainActivity. The app's
     * private files directory is passed first as --data-dir so logs, shader dumps and caches land
     * in app storage instead of the (unwritable) process directory. The launch options of the
     * game's presets that are on come last (PresetLaunchArgs).
     */
    override fun getArguments(): Array<String> {
        val launchArgs = intent?.getStringArrayExtra(LaunchArgs.EXTRA_GAME_ARGS) ?: emptyArray()
        // PPSA24156 on the experimental tessellation path: capture the *native*
        // SPIR-V modules and graphics pipeline state before vkCreateGraphicsPipelines
        // enters Turnip. These files are needed to reproduce its null dereference.
        // Other games retain the existing command line and no shader dump overhead.
        val captureGranTurismo = launchArgs.contains(LaunchArgs.FLAG_TESSELLATION) &&
            (intent?.getStringExtra(LaunchArgs.EXTRA_GAME_PATH)
                ?: LaunchArgs.gamePath(launchArgs))?.contains("PPSA24156", ignoreCase = true) == true
        val captureDemonsLighting = DemonsSoulsDiagnosticArgs.shouldDumpShaders(launchArgs)
        val diagnosticArgs = when {
            captureGranTurismo ->
                arrayOf("--dump-shaders", java.io.File(filesDir, "gt-pipeline-dumps").absolutePath)
            captureDemonsLighting ->
                arrayOf("--dump-shaders", java.io.File(filesDir, "ds-lighting-dumps").absolutePath)
            else -> emptyArray()
        }
        // Explicit native flag: the old environment-only profiler request could
        // be absent from launch diagnostics and leave no GPU timings to export.
        val explicitEnv=intent?.getStringArrayExtra(LaunchArgs.EXTRA_ENV).orEmpty()
        fun envValue(key: String) = explicitEnv.lastOrNull { it.startsWith("$key=") }?.substringAfter('=')
        val gpuProfile=envValue("KYTY_GPU_PROFILE")=="1" || envValue("KYTY_DS_READBACK_PROFILE")=="1"
        val profileArgs=if(gpuProfile) arrayOf(
            "--perf-stats", "--env", "KYTY_GPU_TIMER="+(envValue("KYTY_GPU_TIMER") ?: "1"),
            "--env", "KYTY_PERF_GPU_TOP="+(envValue("KYTY_PERF_GPU_TOP") ?: "30"),
            "--env", "KYTY_GPU_PROBE_MS="+(envValue("KYTY_GPU_PROBE_MS") ?: "0")
        ) else emptyArray()
        val baseArgs = launchArgs + diagnosticArgs + profileArgs
        val merged=PresetLaunchArgs.apply(
            arrayOf(LaunchArgs.FLAG_DATA_DIR, filesDir.absolutePath) + baseArgs +
                debug.args(baseArgs, DebugSession.shaderFolder(this).path),
            presetLaunch,
        )
        val result = debug.override(PresentationOptions.applyToArgs(merged,intent?.getStringArrayExtra(LaunchArgs.EXTRA_ENV)))
        // Everything else stays as in a game start: the translation depends on it.
        return if (preparing) result + arrayOf(LaunchArgs.FLAG_PREPARE_SHADERS,
            ShaderPreparation.progressFile(this).absolutePath) else result
    }

    /**
     * Runs inside SDL's onCreate before any native call. Throwing here makes SDL show its
     * broken-library dialog instead of crashing, and the message is our own.
     */
    override fun loadLibraries() {
        if (!NativeLibrary.isInstalled(this)) {
            throw UnsatisfiedLinkError(this.tr("Core library missing. Reinstall a complete APK."))
        }
        super.loadLibraries()
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        // Before super.onCreate: SDL loads the emulator (and Mesa reads TU_DEBUG etc.) from there on.
        debug = DebugSession.config(this)
        GameEnvironment.apply(debug.mergeEnv(intent?.getStringArrayExtra(LaunchArgs.EXTRA_ENV)))
        // Also before super.onCreate: the game's config presets must be in place when it boots.
        // The path comes from the launch args too, so adb launches (tools/kyrun.sh) get them as well.
        presetLaunch = GamePresets(this, LauncherSettings(this)).prepareLaunch(
            intent?.getStringExtra(LaunchArgs.EXTRA_GAME_PATH)
                ?: intent?.getStringArrayExtra(LaunchArgs.EXTRA_GAME_ARGS)?.let(LaunchArgs::gamePath),
        )
        // Capture the ACTUAL native arguments after preset merging, not the
        // launcher base arguments that omit --render-scale and --game-patch.
        // Must run before SDL starts so even a native crash has this record.
        Diagnostics.saveLaunch(
            this,
            intent?.getStringExtra(LaunchArgs.EXTRA_GAME_PATH) ?: "(unknown)",
            getArguments(),
        )
        timeline = DebugSession.onGameStart(this, debug, getArguments())
        super.onCreate(savedInstanceState)
        requestedOrientation = android.content.pm.ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE
        enterImmersiveMode()
        if (!mBrokenLibraries) if (preparing) installPreparation() else installOverlays()
    }

    private fun installPreparation() {
        val created = ShaderPreparationView(this)
        addContentView(created.view,
            ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))
        preparation = created
    }

    @Suppress("OVERRIDE_DEPRECATION", "DEPRECATION", "MissingSuperCall")
    override fun onBackPressed() {
        preparation?.requestStop() ?: super.onBackPressed()
    }

    private fun installOverlays() {
        val launch = intent ?: return
        val created = GameOverlays(
            activity = this,
            gamePath = launch.getStringExtra(LaunchArgs.EXTRA_GAME_PATH),
            touchControls = launch.getBooleanExtra(LaunchArgs.EXTRA_TOUCH_CONTROLS, true),
            hud = launch.getBooleanExtra(LaunchArgs.EXTRA_HUD, false),
            hudMode = HudMode.fromStorage(launch.getStringExtra(LaunchArgs.EXTRA_HUD_MODE)),
            onMark = if (timeline != null) ::markMoment else null,
        )
        addContentView(
            created.root,
            ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT),
        )
        overlays = created
    }

    /** Notes the moment in the log and timeline, and keeps a picture of the scene for the report. */
    private fun markMoment() {
        val number = ++marks
        Log.i("YasminDebug", "MARK $number")
        timeline?.note("mark-$number")
        val surface = mSurface ?: return
        if (surface.width < 2 || surface.height < 2 || !surface.holder.surface.isValid) return
        val picture = Bitmap.createBitmap(surface.width / 2, surface.height / 2, Bitmap.Config.ARGB_8888)
        PixelCopy.request(surface, picture, { result ->
            if (result == PixelCopy.SUCCESS) Thread {
                try {
                    java.io.File(DebugSession.folder(this), "mark-$number.jpg").outputStream().use {
                        picture.compress(Bitmap.CompressFormat.JPEG, 85, it)
                    }
                } catch (e: java.io.IOException) {
                    Log.w("YasminDebug", "Mark picture not saved", e)
                }
            }.start() else Log.w("YasminDebug", "Mark picture failed: $result")
        }, Handler(Looper.getMainLooper()))
        android.widget.Toast.makeText(this, tr("Marked. The report includes a picture of this moment."),
            android.widget.Toast.LENGTH_SHORT).show()
    }

    /** The emulator's one-button error message, in the launcher's language and look. */
    override fun messageboxCreateAndShow(args: Bundle) {
        val ids = args.getIntArray("buttonIds")
        val message = args.getString("message").orEmpty()
        if (ids?.size != 1) return super.messageboxCreateAndShow(args)
        val title = args.getString("title").orEmpty()
        // "explanation, blank line, technical detail"
        val text = buildString {
            append(tr(message.substringBefore("\n\n")))
            if (title == "GPU device lost" && debug.level != DebugLevel.GPU_CRASH)
                append("\n\n").append(tr("To find the cause: Settings → Debug → GPU crash, then start the game again."))
            message.substringAfter("\n\n", "").takeIf { it.isNotEmpty() }?.let { append("\n\n").append(it) }
        }
        AlertDialog.Builder(this).setTitle(tr(title)).setMessage(text).setCancelable(false)
            .setPositiveButton(args.getStringArray("buttonTexts")?.firstOrNull() ?: "OK") { _, _ ->
                messageboxSelection[0] = ids[0]
            }
            .setOnDismissListener {
                // SDL's thread waits on this monitor for the answer.
                synchronized(messageboxSelection) {
                    @Suppress("PLATFORM_CLASS_MAPPED_TO_KOTLIN")
                    (messageboxSelection as Object).notify()
                }
            }
            .open()
    }

    override fun onResume() {
        CrashDiagnostics.phase("game-resume")
        super.onResume()
        requestedOrientation = android.content.pm.ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE
        overlays?.onResume()
        preparation?.start()
        timeline?.start()
    }

    override fun onPause() {
        CrashDiagnostics.phase("game-pause")
        overlays?.onPause()
        preparation?.pause()
        timeline?.stop()
        super.onPause()
    }

    /** SDL_SetWindowTitle lands here; the emulator puts its frame counter and FPS in the title. */
    override fun onTitleChanged(title: CharSequence?, color: Int) {
        CrashDiagnostics.title()
        super.onTitleChanged(title, color)
        overlays?.onTitle(title)
        timeline?.onTitle(title)
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) enterImmersiveMode()
    }

    override fun onStop() {
        CrashDiagnostics.phase("game-stop")
        super.onStop()
    }

    override fun onDestroy() {
        CrashDiagnostics.stop()
        super.onDestroy()
    }

    override fun onTrimMemory(level: Int) {
        CrashDiagnostics.phase("trim-memory-$level")
        super.onTrimMemory(level)
    }

    private fun enterImmersiveMode() {
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        window.attributes = window.attributes.apply {
            layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
        }
        window.insetsController?.let { controller ->
            controller.systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            controller.hide(WindowInsets.Type.systemBars())
        }
    }
}
