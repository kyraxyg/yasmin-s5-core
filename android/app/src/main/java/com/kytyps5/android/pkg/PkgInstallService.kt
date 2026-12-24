package com.kytyps5.android.pkg

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.net.Uri
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.PowerManager
import android.system.Os
import android.util.Log
import com.example.pkgextractor.NativeBridge
import com.kytyps5.android.LauncherLocale
import com.kytyps5.android.MainActivity
import com.kytyps5.android.R
import com.kytyps5.android.tr
import java.io.File
import java.io.FileInputStream

/** What the launcher shows about the running or last package installation. */
sealed interface PkgState {
    data object Idle : PkgState
    data class Running(val progress: PkgProgress) : PkgState
    data class Done(val title: String) : PkgState
    data class Failed(val message: String) : PkgState
}

/**
 * Extracts a package in the foreground (notification with progress and Cancel), so a 100 GB game
 * keeps installing with the screen off or another app open.
 */
class PkgInstallService : Service() {

    override fun attachBaseContext(newBase: Context) = super.attachBaseContext(LauncherLocale.wrap(newBase))
    override fun onBind(intent: Intent?): IBinder? = null

    private var lastStartId = 0

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        lastStartId = startId
        if (intent?.action == ACTION_CANCEL) {
            installer?.cancel()
            if (installer == null) stopSelf(startId)
            return START_NOT_STICKY
        }
        startForeground(NOTIFICATION_ID, notification(null), ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC)
        val uri = intent?.data
        val root = intent?.getStringExtra(EXTRA_ROOT)
        if (installer != null) return START_NOT_STICKY // one at a time; the launcher disables the button
        if (uri == null || root == null) {
            stopSelf(startId)
            return START_NOT_STICKY
        }
        val job = PkgInstaller(JniExtractor)
        installer = job
        publish(PkgState.Running(PkgProgress(0, 0, null)))
        Thread({ run(job, uri, File(root)) }, "PkgInstall").start()
        return START_NOT_STICKY
    }

    private fun run(job: PkgInstaller, uri: Uri, root: File) {
        val lock = getSystemService(PowerManager::class.java)
            .newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "YasminS5:pkg-install")
        val state = try {
            lock.acquire(MAX_RUN_MS)
            val descriptor = contentResolver.openFileDescriptor(uri, "r")
                ?: throw PkgInstallException(PkgError.NOT_A_PACKAGE, uri.toString())
            val entry = descriptor.use { fd ->
                val path = "/proc/self/fd/${fd.fd}"
                val kind = FileInputStream(path).use(PkgKind::of)
                job.install(kind, path, Os.fstat(fd.fileDescriptor).st_size, root) { progress ->
                    publish(PkgState.Running(progress))
                    getSystemService(NotificationManager::class.java).notify(NOTIFICATION_ID, notification(progress))
                }
            }
            PkgState.Done(entry.title)
        } catch (e: Exception) {
            Log.e(TAG, "Package install failed", e)
            PkgState.Failed(describe(this, e))
        } finally {
            if (lock.isHeld) lock.release()
        }
        MAIN.post {
            installer = null
            publish(state)
            stopForeground(STOP_FOREGROUND_REMOVE)
            stopSelf(lastStartId)
        }
    }

    /** Android 15 stops dataSync services after six hours in a day: end cleanly, not with a crash. */
    override fun onTimeout(startId: Int, fgsType: Int) {
        Log.w(TAG, "Foreground time limit reached")
        installer?.cancel()
        stopForeground(STOP_FOREGROUND_REMOVE)
        stopSelf()
    }

    private fun notification(progress: PkgProgress?): Notification {
        getSystemService(NotificationManager::class.java).createNotificationChannel(
            NotificationChannel(CHANNEL, tr("Instalar PKG"), NotificationManager.IMPORTANCE_LOW))
        val flags = PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT
        val open = PendingIntent.getActivity(this, 0, Intent(this, MainActivity::class.java)
            .addFlags(Intent.FLAG_ACTIVITY_CLEAR_TOP or Intent.FLAG_ACTIVITY_SINGLE_TOP), flags)
        val cancel = PendingIntent.getService(this, 1, cancelIntent(this), flags)
        val percent = progress?.percent ?: -1
        return Notification.Builder(this, CHANNEL)
            .setSmallIcon(android.R.drawable.stat_sys_download)
            .setContentTitle(progress?.title ?: tr("Instalar PKG"))
            .setContentText(progressText(this, progress))
            .setProgress(100, percent.coerceAtLeast(0), percent < 0)
            .setOngoing(true)
            .setOnlyAlertOnce(true)
            .setContentIntent(open)
            .addAction(Notification.Action.Builder(null, tr("Cancelar"), cancel).build())
            .build()
    }

    private object JniExtractor : PkgExtractor {
        override fun extract(path: String, out: String) = NativeBridge.extractPs5(path, out)
        override fun cancel() = NativeBridge.cancelPs5()
        override fun done() = NativeBridge.ps5Done()
        override fun total() = NativeBridge.ps5Total()
    }

    companion object {
        private const val TAG = "YasminPkg"
        private const val CHANNEL = "pkg_install"
        private const val NOTIFICATION_ID = 41
        private const val ACTION_CANCEL = "com.kytyps5.android.pkg.CANCEL"
        private const val EXTRA_ROOT = "root"
        private const val MAX_RUN_MS = 6L * 60 * 60 * 1000
        private val MAIN = Handler(Looper.getMainLooper())

        @Volatile private var installer: PkgInstaller? = null
        @Volatile var state: PkgState = PkgState.Idle
            private set

        /** Called on the main thread with every change; the launcher sets it while it is visible. */
        var listener: ((PkgState) -> Unit)? = null

        val isRunning: Boolean get() = installer != null

        private fun publish(next: PkgState) {
            state = next
            MAIN.post { listener?.invoke(state) }
        }

        /** The launcher has shown the last result. */
        fun acknowledge() {
            if (state !is PkgState.Running) state = PkgState.Idle
        }

        fun start(context: Context, uri: Uri, root: File) {
            context.startForegroundService(Intent(context, PkgInstallService::class.java)
                .setData(uri).putExtra(EXTRA_ROOT, root.path)
                .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION))
        }

        fun cancel(context: Context) {
            context.startService(cancelIntent(context))
        }

        private fun cancelIntent(context: Context) =
            Intent(context, PkgInstallService::class.java).setAction(ACTION_CANCEL)

        fun progressText(context: Context, progress: PkgProgress?): String =
            if (progress == null || progress.percent < 0) context.tr("Reading the package…")
            else context.tr("Extracting: %1\$s of %2\$s (%3\$s)", PkgInstaller.gib(progress.done),
                PkgInstaller.gib(progress.total), "${progress.percent}%")

        fun describe(context: Context, e: Exception): String {
            val failure = e as? PkgInstallException ?: return e.message ?: e.javaClass.simpleName
            return when (failure.error) {
                PkgError.PS4_PACKAGE -> context.tr("This is a PS4 package. Only PS5 packages can be installed.")
                PkgError.NOT_A_PACKAGE -> context.tr("This file is not a PS5 package, or it is one part of a split package. Join the parts first.")
                PkgError.NO_SPACE -> context.tr("Not enough free space on this storage. %1\$s", failure.detail)
                PkgError.FOLDER -> context.tr("Could not write to this folder: %1\$s", failure.detail)
                PkgError.ALREADY_INSTALLED -> context.tr("Game already installed: %1\$s", failure.detail)
                PkgError.CANCELLED -> context.tr("Installation cancelled.")
                PkgError.FILE_TOO_LARGE -> context.tr("This storage does not accept files over 4 GB (FAT32). Format the SD card as exFAT.")
                PkgError.NO_EBOOT -> context.tr("Pacote sem eboot.bin")
                PkgError.BAD_TITLE_ID -> context.tr("Identificador de jogo inválido")
                PkgError.EXTRACTOR -> context.tr("The package could not be extracted: %1\$s", failure.detail)
            }
        }
    }
}
