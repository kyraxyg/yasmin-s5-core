package com.kytyps5.android.drivers

import android.app.Activity
import com.kytyps5.android.Palette
import com.kytyps5.android.YasminUi
import com.kytyps5.android.open
import com.kytyps5.android.tr
import com.kytyps5.android.trDetail
import android.app.AlertDialog
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import com.kytyps5.android.DriverImportResult
import com.kytyps5.android.GpuDriver
import com.kytyps5.android.GpuDriverStore
import java.io.File
import java.io.IOException
import java.util.Locale
import java.util.concurrent.ExecutorService
import java.util.concurrent.Executors
import java.util.concurrent.RejectedExecutionException
import java.util.concurrent.atomic.AtomicBoolean

/**
 * Online driver browser: lists releases of the curated GitHub repos, marks packages that suit this
 * GPU (see [DriverAdvisor]), downloads one with sha256 verification and installs it into the store.
 * Layout and flow follow RPCSX-UI-Android's GpuDriversScreen (GPL-2.0), rebuilt with platform views.
 */
class DriverBrowserDialog(
    private val activity: Activity,
    private val store: GpuDriverStore,
    private val adrenoModel: () -> Int?,
    private val onInstalled: (GpuDriver, useNow: Boolean) -> Unit,
) {
    private val catalog = DriverCatalog(ReleaseCache(File(activity.cacheDir, CACHE_DIR)), GitHubReleaseSource())
    private val downloader = DriverDownloader(File(activity.cacheDir, DOWNLOAD_DIR))
    private val ui = YasminUi(activity)
    private val Int.dp: Int get() = ui.dp(this)

    private lateinit var status: TextView
    private lateinit var list: LinearLayout
    private var repo: DriverRepo = DriverRepo.CURATED.first()
    private var request = 0
    @Volatile
    private var model: Int? = null
    private val cancelled = AtomicBoolean(false)
    private var busy = false

    /** Network and install work of this dialog only, so a long download never blocks library scans. */
    private val worker: ExecutorService = Executors.newSingleThreadExecutor()

    fun show() {
        val picker = ui.picker(DriverRepo.CURATED.map { it.label }, 0) {
            repo = DriverRepo.CURATED[it]
            load(forceRefresh = false)
        }
        status = ui.dim("")
        list = ui.column()
        val content = ui.column(
            LinearLayout(activity).apply {
                gravity = Gravity.CENTER_VERTICAL
                addView(picker, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply { marginEnd = 10.dp })
                addView(ui.button(activity.tr("Refresh")) { load(forceRefresh = true) })
            },
            status, list,
        ).apply { setPadding(18.dp, 8.dp, 18.dp, 8.dp) }
        AlertDialog.Builder(activity)
            .setTitle(activity.tr("Download GPU drivers"))
            .setView(ScrollView(activity).apply { addView(content) })
            .setNegativeButton(activity.tr("Close"), null)
            .setOnDismissListener {
                cancelled.set(true)
                worker.shutdown()
            }
            .open()
        load(forceRefresh = false)
    }

    private fun load(forceRefresh: Boolean) {
        val current = ++request
        val target = repo
        status.text = activity.tr("Loading %1\$s…", target.slug)
        list.removeAllViews()
        background {
            if (model == null) model = adrenoModel()
            val result = catalog.releases(target, forceRefresh)
            onUi { if (current == request) render(result) }
        }
    }

    private fun render(result: CatalogResult) {
        list.removeAllViews()
        val gpu = model?.let { "Adreno $it" } ?: activity.tr("GPU not detected")
        when (result) {
            is CatalogResult.Failure -> status.text = "$gpu · ${activity.trDetail(result.message)}"
            is CatalogResult.Releases -> {
                val source = if (result.fromCache) activity.tr("cached") else activity.tr("live")
                status.text = listOfNotNull(activity.tr("%1\$s · %2\$s releases (%3\$s)", gpu, result.releases.size, source), result.note?.let { activity.trDetail(it) }).joinToString("\n")
                result.releases.forEach(::addRelease)
            }
        }
    }

    private fun addRelease(release: DriverRelease) {
        val pre = if (release.prerelease) activity.tr(" · pre-release") else ""
        list.addView(ui.heading("${release.title}  ${release.publishedDate}$pre", 17f).apply { setPadding(0, 8.dp, 0, 0) })
        release.assets
            .map { it to DriverAdvisor.advise(model, release.tag, it.name) }
            .sortedBy { it.second.verdict.rank }
            .forEach { (asset, advice) -> ui.add(list, assetRow(asset, advice)) }
    }

    private fun assetRow(asset: DriverAsset, advice: DriverAdvisor.Advice): View = LinearLayout(activity).apply {
        gravity = Gravity.CENTER_VERTICAL
        background = ui.rounded(Palette.RAISED, YasminUi.CONTROL_RADIUS)
        setPadding(16.dp, 10.dp, 10.dp, 10.dp)
        val badge = activity.tr(advice.verdict.badge).let { if (it.isEmpty()) "" else "$it: " }
        val recommended = advice.verdict == DriverAdvisor.Verdict.RECOMMENDED
        addView(ui.column(
            ui.text("${asset.name}  (${megabytes(asset.size)})", bold = true),
            ui.dim(badge + activity.trDetail(advice.reason), if (recommended) Palette.ACCENT else Palette.SECONDARY),
            gapDp = 2,
        ), LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply { marginEnd = 10.dp })
        addView(ui.button(activity.tr("Get"), if (recommended) YasminUi.Kind.PRIMARY else YasminUi.Kind.TEXT) { download(asset) })
    }

    private fun download(asset: DriverAsset) {
        if (busy) {
            status.text = activity.tr("Wait for the current download or install to finish.")
            return
        }
        busy = true
        status.text = activity.tr("Downloading %1\$s…", asset.name)
        background {
            var lastPercent = -1
            val result = downloader.download(
                asset,
                onProgress = { done, total ->
                    val percent = if (total > 0) (done * 100 / total).toInt() else (done shr 20).toInt()
                    if (percent != lastPercent) {
                        lastPercent = percent
                        val progress = if (total > 0) "$percent%" else "$percent MB"
                        onUi { status.text = activity.tr("Downloading %1\$s…", asset.name) + " $progress" }
                    }
                },
                isCancelled = cancelled::get,
            )
            onUi(orElse = { (result as? DownloadResult.Done)?.file?.delete() }) {
                when (result) {
                    is DownloadResult.Failure -> {
                        busy = false
                        status.text = activity.trDetail(result.message)
                    }
                    is DownloadResult.Done -> confirmInstall(asset, result)
                }
            }
        }
    }

    private fun confirmInstall(asset: DriverAsset, done: DownloadResult.Done) {
        status.text = activity.tr("Downloaded %1\$s.", asset.name)
        val check = when (done.verified) {
            true -> activity.tr("✓ matches the sha256 GitHub published")
            null -> activity.tr("GitHub published no checksum for this file")
            false -> activity.tr("✗ mismatch")
        }
        AlertDialog.Builder(activity)
            .setTitle(activity.tr("Install %1\$s?", asset.name))
            .setMessage("sha256: ${done.sha256}\n$check")
            .setPositiveButton(activity.tr("Install and use")) { _, _ -> install(done.file, useNow = true) }
            .setNeutralButton(activity.tr("Install only")) { _, _ -> install(done.file, useNow = false) }
            .setNegativeButton(activity.tr("Cancel")) { _, _ ->
                done.file.delete()
                busy = false
            }
            .setOnCancelListener {
                done.file.delete()
                busy = false
            }
            .open()
    }

    private fun install(file: File, useNow: Boolean) {
        status.text = activity.tr("Installing…")
        background {
            val result = try {
                file.inputStream().use(store::import)
            } catch (e: IOException) {
                DriverImportResult.Failure(activity.tr("Could not read %1\$s: %2\$s", file.name, e.message.orEmpty()))
            } finally {
                file.delete()
            }
            // The install outcome must reach the launcher even if this dialog was closed meanwhile.
            activity.runOnUiThread {
                busy = false
                if (activity.isDestroyed) return@runOnUiThread
                when (result) {
                    is DriverImportResult.Imported -> {
                        status.text = activity.tr("Installed %1\$s.", result.driver.label)
                        onInstalled(result.driver, useNow)
                    }
                    is DriverImportResult.Failure -> status.text = activity.trDetail(result.message)
                }
            }
        }
    }

    /** Runs [task] off the UI thread; after the dialog closed (executor shut down) it is skipped. */
    private fun background(task: () -> Unit) {
        try {
            worker.execute(task)
        } catch (e: RejectedExecutionException) {
            busy = false
        }
    }

    /** Runs [block] on the UI thread unless the dialog or activity has gone away meanwhile. */
    private fun onUi(orElse: () -> Unit = {}, block: () -> Unit) {
        activity.runOnUiThread {
            if (cancelled.get() || activity.isFinishing || activity.isDestroyed) orElse() else block()
        }
    }

    private fun megabytes(bytes: Long): String = String.format(Locale.US, "%.1f MB", bytes / 1_048_576.0)

    private companion object {
        const val CACHE_DIR = "driver_catalog"
        const val DOWNLOAD_DIR = "driver_downloads"
    }
}
