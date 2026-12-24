package com.kytyps5.android

import android.app.Activity
import android.app.AlertDialog
import android.content.ActivityNotFoundException
import android.content.Intent
import android.net.Uri
import android.view.View
import android.widget.LinearLayout
import com.kytyps5.android.drivers.DriverBrowserDialog
import java.io.IOException
import java.util.concurrent.ExecutorService

/**
 * Launcher UI for custom Vulkan drivers: shows the global choice, imports driver packages through
 * the system file picker, and offers per-game overrides. The chosen driver's directory reaches the
 * emulator as --gpu-driver (see [LaunchArgs.forGame]).
 */
class GpuDriverPanel(
    private val activity: Activity,
    private val settings: LauncherSettings,
    private val worker: ExecutorService,
    private val post: (Runnable) -> Unit,
    private val showMessage: (String) -> Unit,
) {
    val store = GpuDriverStore(activity.filesDir)
    private val ui = YasminUi(activity)

    /** Every driver as a row; the chosen one is the global driver. */
    val list: LinearLayout = ui.column()

    fun actions(): Array<View> = arrayOf(
        ui.button(activity.tr("Remove"), YasminUi.Kind.DANGER_TEXT, ::chooseToRemove),
        ui.button(activity.tr("Download"), action = ::openBrowser),
        ui.button(activity.tr("Import Turnip ZIP"), YasminUi.Kind.PRIMARY, ::openPicker),
    )

    /** Driver directory for [gamePath] (per-game override, else global), or null for the system driver. */
    fun driverDirFor(gamePath: String): String? =
        GpuDriverChoice.resolve(settings.gpuDriverId, settings.gameGpuDriverOverride(gamePath)) {
            store.find(it) != null
        }?.let { store.find(it)?.directory?.absolutePath }

    /** Short label for a game row's driver button. */
    fun gameButtonText(gamePath: String): String {
        val override = settings.gameGpuDriverOverride(gamePath) ?: return activity.tr("Driver: global")
        return activity.tr("Driver: %1\$s", nameOf(override))
    }

    /** Per-game override dialog: follow global, system driver, or one imported driver. */
    fun chooseForGame(game: GameEntry, onChosen: () -> Unit) {
        val drivers = store.list()
        val labels = listOf(activity.tr("Use global (%1\$s)", nameOf(settings.gpuDriverId)), activity.tr(SYSTEM_LABEL)) + drivers.map { it.label }
        val values = listOf<String?>(null, LauncherSettings.SYSTEM_DRIVER) + drivers.map { it.id }
        val checked = values.indexOf(settings.gameGpuDriverOverride(game.path)).coerceAtLeast(0)
        AlertDialog.Builder(activity)
            .setTitle(activity.tr("GPU driver for %1\$s", game.title))
            .setSingleChoiceItems(labels.toTypedArray(), checked) { dialog, which ->
                settings.setGameGpuDriverOverride(game.path, values[which])
                dialog.dismiss()
                onChosen()
            }
            .setNegativeButton(activity.tr("Cancel"), null)
            .open()
    }

    /** Import a package picked with ACTION_OPEN_DOCUMENT; called from onActivityResult. */
    fun onPicked(uri: Uri) {
        showMessage(activity.tr("Importing driver…"))
        worker.execute {
            val result = try {
                activity.contentResolver.openInputStream(uri)?.use(store::import)
                    ?: DriverImportResult.Failure(activity.tr("Could not open the picked file."))
            } catch (e: IOException) {
                DriverImportResult.Failure(activity.tr("Could not open selected file: %1\$s", e.message.orEmpty()))
            } catch (e: SecurityException) {
                DriverImportResult.Failure(activity.tr("No permission to read the picked file."))
            }
            post(Runnable {
                when (result) {
                    is DriverImportResult.Imported -> {
                        settings.gpuDriverId = result.driver.id
                        showMessage(activity.tr("Imported %1\$s; it is now the global GPU driver.", result.driver.label))
                    }
                    is DriverImportResult.Failure -> showMessage(activity.trDetail(result.message))
                }
                refresh()
            })
        }
    }

    /** GPU model for driver recommendations, detected once via EGL (call off the main thread). */
    @Volatile
    private var adrenoModel: Int? = null
    @Volatile
    private var adrenoProbed = false

    private fun detectAdreno(): Int? {
        if (!adrenoProbed) {
            adrenoModel = AdrenoGpu.detectModel()
            adrenoProbed = true
        }
        return adrenoModel
    }

    private fun openBrowser() {
        DriverBrowserDialog(activity, store, ::detectAdreno) { driver, useNow ->
            if (useNow) settings.gpuDriverId = driver.id
            showMessage(if (useNow) activity.tr("Installed %1\$s; it is now the global GPU driver.", driver.label) else activity.tr("Installed %1\$s.", driver.label))
            refresh()
        }.show()
    }

    private fun chooseToRemove() {
        val drivers = store.list()
        if (drivers.isEmpty()) {
            showMessage(activity.tr("No imported GPU drivers."))
            return
        }
        AlertDialog.Builder(activity)
            .setTitle(activity.tr("Remove GPU driver"))
            .setItems(drivers.map { it.label }.toTypedArray()) { _, which ->
                val driver = drivers[which]
                if (store.delete(driver.id)) {
                    if (settings.gpuDriverId == driver.id) settings.gpuDriverId = LauncherSettings.SYSTEM_DRIVER
                    showMessage(activity.tr("Removed %1\$s.", driver.label))
                } else {
                    showMessage(activity.tr("Could not remove %1\$s.", driver.label))
                }
                refresh()
            }
            .setNegativeButton(activity.tr("Cancel"), null)
            .open()
    }

    private fun openPicker() {
        val intent = Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE)
            type = "*/*"
            putExtra(Intent.EXTRA_MIME_TYPES, arrayOf("application/zip", "application/x-zip-compressed", "application/octet-stream"))
        }
        try {
            activity.startActivityForResult(intent, REQUEST_PICK_DRIVER)
        } catch (e: ActivityNotFoundException) {
            showMessage(activity.tr("No file picker is available on this device."))
        }
    }

    /** Re-reads the global choice, e.g. after the first-run default driver setup changed it. */
    fun refresh() {
        val drivers = store.list()
        val rows = listOf(Triple(LauncherSettings.SYSTEM_DRIVER, activity.tr(SYSTEM_LABEL), "")) +
            drivers.map { Triple(it.id, it.label, "") }
        val chosen = settings.gpuDriverId
        val missing = if (rows.any { it.first == chosen }) emptyList() else listOf(Triple(chosen, nameOf(chosen), ""))
        list.removeAllViews()
        list.addView(ui.radioRows(missing + rows, chosen) { settings.gpuDriverId = it })
    }

    private fun nameOf(id: String): String =
        if (id == LauncherSettings.SYSTEM_DRIVER) activity.tr(SYSTEM_LABEL) else store.find(id)?.label ?: activity.tr("System driver (missing: %1\$s)", id)

    companion object {
        const val REQUEST_PICK_DRIVER = 2
        private const val SYSTEM_LABEL = "System driver"
    }
}
