package com.kytyps5.android.pkg

import com.kytyps5.android.GameEntry
import com.kytyps5.android.GameLibrary
import java.io.File
import java.io.IOException

/** The native extractor, behind an interface so the install steps are testable on the host. */
interface PkgExtractor {
    /** Writes `<out>/app0`; empty string on success, else the error. */
    fun extract(path: String, out: String): String?
    fun cancel()
    fun done(): Long
    fun total(): Long
}

enum class PkgError {
    PS4_PACKAGE, NOT_A_PACKAGE, NO_SPACE, FOLDER, ALREADY_INSTALLED, CANCELLED, FILE_TOO_LARGE,
    NO_EBOOT, BAD_TITLE_ID, EXTRACTOR,
}

class PkgInstallException(val error: PkgError, detail: String = "") : IOException(detail.ifEmpty { error.name }) {
    val detail: String = detail
}

data class PkgProgress(val done: Long, val total: Long, val title: String?) {
    /** 0..100, or -1 while the package is still being read. */
    val percent: Int get() = if (total <= 0) -1 else (done.coerceIn(0, total) * 100 / total).toInt()
}

/**
 * Installs one PS5 package as an extracted game folder `<root>/<TITLE_ID>`, which the emulator runs
 * directly from internal storage or an SD card. Work happens in a hidden staging folder on the same
 * volume, so a failure or a cancel never leaves a half-written game in the library.
 */
class PkgInstaller(
    private val extractor: PkgExtractor,
    private val freeBytes: (File) -> Long = { it.usableSpace },
    private val pollMs: Long = 500,
) {
    @Volatile private var cancelled = false

    fun cancel() {
        cancelled = true
        extractor.cancel()
    }

    fun install(kind: PkgKind, path: String, size: Long, root: File, onProgress: (PkgProgress) -> Unit): GameEntry {
        when (kind) {
            PkgKind.PS4 -> throw PkgInstallException(PkgError.PS4_PACKAGE)
            PkgKind.UNKNOWN -> throw PkgInstallException(PkgError.NOT_A_PACKAGE)
            PkgKind.PS5 -> Unit
        }
        if (!root.isDirectory && !root.mkdirs()) throw PkgInstallException(PkgError.FOLDER, root.path)
        // Extracted files are at least as large as the compressed package.
        val free = freeBytes(root)
        if (size > free) throw PkgInstallException(PkgError.NO_SPACE, needed(size, free))
        val staging = newStaging(root)
        try {
            val error = runExtraction(path, staging, root, onProgress)
            if (cancelled) throw PkgInstallException(PkgError.CANCELLED)
            if (error == null || error.isNotEmpty()) throw extractorError(error.orEmpty())
            val app = File(staging, "app0")
            if (!File(app, GameLibrary.EBOOT).isFile) throw PkgInstallException(PkgError.NO_EBOOT)
            val id = GameLibrary.readEntry(app).titleId
            if (id == null || !TITLE_ID.matches(id)) throw PkgInstallException(PkgError.BAD_TITLE_ID, id.orEmpty())
            val target = File(root, id)
            if (target.exists()) throw PkgInstallException(PkgError.ALREADY_INSTALLED, id)
            moveTree(app, target)
            return GameLibrary.readEntry(target)
        } finally {
            staging.deleteRecursively()
        }
    }

    /** Runs the extractor on its own thread and watches it: progress, free space, duplicate title. */
    private fun runExtraction(path: String, staging: File, root: File, onProgress: (PkgProgress) -> Unit): String? {
        var result: String? = null
        var failure: Throwable? = null
        val thread = Thread({
            try {
                result = extractor.extract(path, staging.path)
            } catch (t: Throwable) {
                failure = t
            }
        }, "PkgExtract").apply { start() }
        var stop: PkgInstallException? = null
        var entry: GameEntry? = null
        var checkedTotal = -1L
        while (thread.isAlive) {
            try {
                thread.join(pollMs)
            } catch (e: InterruptedException) {
                cancel()
            }
            if (!thread.isAlive) break
            if (cancelled) {
                // Again on purpose: the extractor clears the flag when it starts.
                extractor.cancel()
                continue
            }
            if (entry == null) {
                // sce_sys is written first, so a duplicate is found before gigabytes are copied.
                entry = GameLibrary.readEntry(File(staging, "app0")).takeIf { it.titleId != null }
                val id = entry?.titleId
                if (id != null && TITLE_ID.matches(id) && File(root, id).exists()) {
                    stop = stop ?: PkgInstallException(PkgError.ALREADY_INSTALLED, id)
                }
            }
            val done = extractor.done()
            val total = extractor.total()
            if (total > 0 && total != checkedTotal) {
                checkedTotal = total
                val free = freeBytes(root)
                if (total - done > free) stop = stop ?: PkgInstallException(PkgError.NO_SPACE, needed(total - done, free))
            }
            if (stop != null) extractor.cancel() else onProgress(PkgProgress(done, total, entry?.title))
        }
        stop?.let { throw it }
        failure?.let { throw PkgInstallException(PkgError.EXTRACTOR, it.message ?: it.javaClass.simpleName) }
        return result
    }

    companion object {
        private val TITLE_ID = Regex("[A-Za-z0-9_-]{1,48}")
        const val STAGING_PREFIX = ".pkg-"

        private fun newStaging(root: File): File {
            for (n in 0..999) {
                val folder = File(root, STAGING_PREFIX + System.currentTimeMillis().toString(36) + "-" + n)
                if (folder.mkdir()) return folder
            }
            throw PkgInstallException(PkgError.FOLDER, root.path)
        }

        /** Folder rename first; some FUSE volumes refuse it, so fall back to renaming file by file. */
        internal fun moveTree(from: File, to: File, renameFolder: (File, File) -> Boolean = File::renameTo) {
            if (renameFolder(from, to)) return
            for (file in from.walkTopDown()) {
                val target = File(to, file.relativeTo(from).path)
                val ok = if (file.isDirectory) target.isDirectory || target.mkdirs() else file.renameTo(target)
                if (!ok) {
                    to.deleteRecursively()
                    throw PkgInstallException(PkgError.FOLDER, target.path)
                }
            }
        }

        internal fun extractorError(message: String): PkgInstallException {
            val lower = message.lowercase()
            return when {
                // EFBIG: a file over 4 GiB on a FAT32 card.
                "file too large" in lower || "os error 27" in lower -> PkgInstallException(PkgError.FILE_TOO_LARGE)
                "no space left" in lower || "os error 28" in lower -> PkgInstallException(PkgError.NO_SPACE)
                else -> PkgInstallException(PkgError.EXTRACTOR, message)
            }
        }

        private fun needed(need: Long, free: Long) = "${gib(need)} / ${gib(free)}"
        fun gib(bytes: Long): String = String.format(java.util.Locale.US, "%.1f GB", bytes / 1e9)
    }
}
