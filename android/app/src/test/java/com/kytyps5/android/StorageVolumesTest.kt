package com.kytyps5.android

import java.io.File
import org.junit.Assert.assertEquals
import org.junit.Test

class StorageVolumesTest {
    private val internal = File("/storage/emulated/0")
    private val card = File("/storage/1A2B-3C4D")
    private val main = LauncherSettings.DEFAULT_GAMES_ROOT

    @Test
    fun installsIntoTheChosenFolderOnItsOwnVolumeOnly() {
        assertEquals(File(main), StorageVolumes.gamesFolderOn(internal, main))
        assertEquals(File(card, "YasminS5Org/games"), StorageVolumes.gamesFolderOn(card, main))
        assertEquals(File(card, "PS5"), StorageVolumes.gamesFolderOn(card, "/storage/1A2B-3C4D/PS5"))
    }

    @Test
    fun scansTheMainFolderOnlyOnce() {
        val own = { folder: File -> folder.path.contains("YasminS5Org/") }
        assertEquals(listOf(File(card, "YasminS5Org/games")), StorageVolumes.extraRoots(listOf(internal, card), main, own))
        assertEquals(emptyList<File>(), StorageVolumes.extraRoots(listOf(internal, card), "/sdcard/x") { false })
    }

    @Test
    fun findsGamesOfTheAppsInstalledBesideThisOne() {
        val siblings = listOf(File(internal, "YasminS5/games"), File(internal, "KytyPS5/games"))
        assertEquals(siblings, StorageVolumes.extraRoots(listOf(internal), main) { it in siblings })
    }
}
