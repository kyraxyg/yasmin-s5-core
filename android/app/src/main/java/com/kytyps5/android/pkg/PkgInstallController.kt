package com.kytyps5.android.pkg

import android.Manifest
import android.app.Activity
import android.content.ActivityNotFoundException
import android.content.Intent
import android.net.Uri
import android.os.Build
import android.os.Environment
import com.kytyps5.android.StorageLocation
import com.kytyps5.android.StorageVolumes
import com.kytyps5.android.ui.ChoiceDialog
import com.kytyps5.android.ui.ModalDialog
import com.kytyps5.android.ui.Text
import com.kytyps5.android.ui.Theme
import java.io.File

/**
 * The launcher's side of a package installation: pick a .pkg, pick the storage, start
 * [PkgInstallService] and report its progress. [onProgress] gets a status line that changes often,
 * [onMessage] a one-off message, [onInstalled] is the moment to rescan the library.
 */
class PkgInstallController(
    private val activity: Activity,
    private val gamesRoot: () -> String,
    private val requestAccess: () -> Unit,
    private val onProgress: (String) -> Unit,
    private val onMessage: (String) -> Unit,
    private val onInstalled: () -> Unit,
) {
    /** Call from onResume: shows the current state and follows it while the launcher is visible. */
    fun attach() {
        PkgInstallService.listener = ::render
        render(PkgInstallService.state)
    }

    /** Call from onPause; a result that arrives meanwhile is shown by the next [attach]. */
    fun detach() {
        PkgInstallService.listener = null
    }

    /** Starts the flow, or offers to cancel the running installation. */
    fun open() {
        if (PkgInstallService.isRunning) {
            ModalDialog(activity, "Cancel the installation?")
                .content(Text.body(activity, "The files extracted so far are deleted.", Theme.TEXT_DIM))
                .primary("Keep installing") { true }
                .secondary("Cancel installation") { PkgInstallService.cancel(activity) }
                .show()
            return
        }
        if (!Environment.isExternalStorageManager()) {
            requestAccess()
            return
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            // Only for the progress notification; the installation works without it.
            activity.requestPermissions(arrayOf(Manifest.permission.POST_NOTIFICATIONS), REQUEST_NOTIFICATIONS)
        }
        val volumes = StorageVolumes.list(activity)
        if (volumes.size > 1) chooseSourceVolume(volumes) else browse(downloads())
    }

    /** A file chosen in the Android picker; the service checks its header. */
    fun onPicked(uri: Uri) = chooseDestination(uri)

    private fun downloads() = Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS)

    private fun chooseSourceVolume(volumes: List<StorageLocation>) {
        ChoiceDialog.show(activity, "Where is the package?", volumes.map(::label) + PICKER_LABEL, NONE) { index ->
            val volume = volumes.getOrNull(index)
            when {
                volume == null -> openPicker()
                volume.removable -> browse(volume.root)
                else -> browse(downloads())
            }
        }
    }

    private fun browse(folder: File) {
        val children = folder.listFiles().orEmpty()
            .filter { !it.name.startsWith(".") && (it.isDirectory || it.isFile && it.extension.equals("pkg", true)) }
            .sortedWith(compareBy<File> { !it.isDirectory }.thenBy { it.name.lowercase() })
        val volumes = StorageVolumes.list(activity)
        val parent = folder.parentFile?.takeIf { volumes.none { volume -> volume.root == folder } && it.canRead() }
        val entries = mutableListOf<Pair<String, () -> Unit>>()
        if (parent != null) entries += "↑ Up one folder" to { browse(parent) }
        else if (volumes.size > 1) entries += "↑ All storage" to { chooseSourceVolume(volumes) }
        children.mapTo(entries) { file ->
            if (file.isDirectory) "${file.name}/" to { browse(file) }
            else "${file.name}  ·  ${PkgInstaller.gib(file.length())}" to { chooseLocalFile(file) }
        }
        entries += PICKER_LABEL to ::openPicker
        ChoiceDialog.show(activity, folder.path, entries.map { it.first }, NONE) { entries[it].second() }
    }

    private fun chooseLocalFile(file: File) {
        val error = when (PkgKind.of(file)) {
            PkgKind.PS5 -> return chooseDestination(Uri.fromFile(file))
            PkgKind.PS4 -> PkgError.PS4_PACKAGE
            PkgKind.UNKNOWN -> PkgError.NOT_A_PACKAGE
        }
        ModalDialog.message(activity, TITLE, PkgInstallService.describe(PkgInstallException(error)))
    }

    private fun openPicker() {
        val picker = Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*")
        try {
            activity.startActivityForResult(picker, REQUEST_PICK_PKG)
        } catch (e: ActivityNotFoundException) {
            onMessage("No file picker is available on this device.")
        }
    }

    private fun chooseDestination(uri: Uri) {
        val volumes = StorageVolumes.list(activity)
        if (volumes.size <= 1) {
            PkgInstallService.start(activity, uri, File(gamesRoot()))
            return
        }
        ChoiceDialog.show(activity, "Where should the game be installed?", volumes.map(::label), NONE) { index ->
            PkgInstallService.start(activity, uri, StorageVolumes.gamesFolderOn(volumes[index].root, gamesRoot()))
        }
    }

    private fun label(volume: StorageLocation) = "${volume.label} (${PkgInstaller.gib(volume.freeBytes)} free)"

    private fun render(state: PkgState) {
        when (state) {
            is PkgState.Idle -> return
            is PkgState.Running -> {
                val text = PkgInstallService.progressText(state.progress)
                onProgress(state.progress.title?.let { "$it: $text" } ?: text)
                return
            }
            is PkgState.Done -> {
                onInstalled()
                onMessage("Installed ${state.title}.")
            }
            is PkgState.Failed -> {
                onMessage("The package was not installed.")
                ModalDialog.message(activity, TITLE, state.message)
            }
        }
        PkgInstallService.acknowledge()
    }

    companion object {
        const val REQUEST_PICK_PKG = 41
        private const val REQUEST_NOTIFICATIONS = 42
        private const val TITLE = "Install package"
        private const val PICKER_LABEL = "Android file picker …"
        private const val NONE = -1
    }
}
