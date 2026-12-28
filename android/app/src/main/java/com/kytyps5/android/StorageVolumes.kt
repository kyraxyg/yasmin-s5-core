package com.kytyps5.android

import android.content.Context
import android.os.Environment
import android.os.storage.StorageManager
import java.io.File

/** A mounted storage the launcher can use by path: internal storage, an SD card or a USB drive. */
data class StorageLocation(val label: String, val root: File, val removable: Boolean) {
    val freeBytes: Long get() = root.usableSpace
}

object StorageVolumes {
    /** Games folder used on a volume that does not hold the chosen one; always scanned if present. */
    const val GAMES_SUBFOLDER = "YasminS5Org/games"

    /** Folders of the apps this one installs beside: games already there are found without a second copy. */
    private val SIBLING_SUBFOLDERS = listOf("YasminS5/games", "KytyPS5/games")

    fun list(context: Context): List<StorageLocation> =
        context.getSystemService(StorageManager::class.java).storageVolumes.mapNotNull { volume ->
            val root = volume.directory ?: return@mapNotNull null
            if (volume.state != Environment.MEDIA_MOUNTED) return@mapNotNull null
            StorageLocation(volume.getDescription(context), root, volume.isRemovable)
        }

    /** The chosen games folder when it is on [volume], else that volume's own default folder. */
    fun gamesFolderOn(volume: File, gamesRoot: String): File =
        if (isInside(canonical(gamesRoot), volume.path)) File(gamesRoot) else File(volume, GAMES_SUBFOLDER)

    /** Extra folders to scan besides [gamesRoot]: the known games folders that exist on each volume. */
    fun extraRoots(volumes: List<File>, gamesRoot: String, exists: (File) -> Boolean = File::isDirectory): List<File> {
        val main = canonical(gamesRoot)
        return volumes.flatMap { volume -> (listOf(GAMES_SUBFOLDER) + SIBLING_SUBFOLDERS).map { File(volume, it) } }
            .filter { exists(it) && !isInside(canonical(it.path), main) }
            .distinctBy { it.path }
    }

    private fun canonical(path: String): String =
        StoragePaths.pathToDocumentId(path)?.let { StoragePaths.documentIdToPath(it) } ?: path.trimEnd('/')

    private fun isInside(path: String, folder: String): Boolean =
        path == folder.trimEnd('/') || path.startsWith(folder.trimEnd('/') + "/")
}
