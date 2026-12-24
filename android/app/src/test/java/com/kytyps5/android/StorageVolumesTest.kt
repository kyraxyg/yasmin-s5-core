package com.kytyps5.android

import java.io.File
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

class StorageVolumesTest {
    @get:Rule val temp = TemporaryFolder()
    private val internal = File("/storage/emulated/0")
    private val card = File("/storage/1A2B-3C4D")

    @Test fun installsIntoTheChosenFolderOnItsOwnVolumeOnly() {
        assertEquals(File("/sdcard/KytyPS5Plus/games"), StorageVolumes.gamesFolderOn(internal, "/sdcard/KytyPS5Plus/games"))
        assertEquals(File(card, "KytyPS5Plus/games"), StorageVolumes.gamesFolderOn(card, "/sdcard/KytyPS5Plus/games"))
        assertEquals(File(card, "PS5"), StorageVolumes.gamesFolderOn(card, "/storage/1A2B-3C4D/PS5"))
    }

    @Test fun scansEachVolumeOnce() {
        val all = listOf(internal, card)
        assertEquals(listOf(File(card, "KytyPS5Plus/games")), StorageVolumes.extraRoots(all, "/sdcard/KytyPS5Plus/games") { true })
        assertEquals(listOf(File(internal, "KytyPS5Plus/games")), StorageVolumes.extraRoots(all, card.path) { true })
        assertEquals(emptyList<File>(), StorageVolumes.extraRoots(all, "/sdcard/x") { false })
    }

    @Test fun mergesTheCardIntoTheLibrary() {
        fun game(root: String, id: String) = File(temp.root, "$root/$id/sce_sys").apply { mkdirs() }
            .let { File(it, "param.json").writeText("""{"titleId":"$id","titleName":"$id"}""") }
        game("a", "PPSA00001"); game("b", "PPSA00002")
        val a = File(temp.root, "a"); val b = File(temp.root, "b"); val missing = File(temp.root, "none")
        fun ids(result: ScanResult) = (result as ScanResult.Found).games.map { it.titleId }
        assertEquals(listOf("PPSA00001", "PPSA00002"), ids(GameLibrary.scan(a, listOf(b))))
        assertEquals(listOf("PPSA00002"), ids(GameLibrary.scan(missing, listOf(b))))
        assertTrue(GameLibrary.scan(missing, emptyList()) is ScanResult.Failure)
    }
}
