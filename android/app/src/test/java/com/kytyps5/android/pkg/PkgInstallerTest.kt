package com.kytyps5.android.pkg

import java.io.File
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

class PkgInstallerTest {
    @get:Rule val temp = TemporaryFolder()
    private val root get() = File(temp.root, "games")

    private open class Fake(
        val body: Fake.(File) -> String?,
    ) : PkgExtractor {
        val cancelled = CountDownLatch(1)
        @Volatile var doneBytes = 0L
        @Volatile var totalBytes = 0L
        override fun extract(path: String, out: String) = body(File(out))
        override fun cancel() = cancelled.countDown()
        override fun done() = doneBytes
        override fun total() = totalBytes
        fun waitCancel(): String { assertTrue(cancelled.await(5, TimeUnit.SECONDS)); return "Cancelled" }
    }

    private fun writeGame(out: File, id: String = "PPSA21567", eboot: Boolean = true) {
        val app = File(out, "app0")
        File(app, "sce_sys").mkdirs()
        File(app, "sce_sys/param.json").writeText("""{"titleId":"$id","titleName":"ASTRO BOT"}""")
        File(app, "data/deep").mkdirs()
        File(app, "data/deep/a.bin").writeText("asset")
        if (eboot) File(app, "eboot.bin").writeText("elf")
    }

    private fun installer(fake: Fake, free: Long = 1_000) = PkgInstaller(fake, { free }, pollMs = 5)

    private fun fails(expected: PkgError, block: () -> Unit) {
        val e = assertThrows(PkgInstallException::class.java) { block() }
        assertEquals(expected, e.error)
        val left = root.listFiles().orEmpty().filter { it.name.startsWith(PkgInstaller.STAGING_PREFIX) }
        assertEquals("staging folder left behind", emptyList<File>(), left)
    }

    @Test fun recognisesPackageKindsFromTheHeader() {
        fun kind(vararg b: Int) = PkgKind.of(ByteArray(b.size) { b[it].toByte() }.inputStream())
        assertEquals(PkgKind.PS5, kind(0x7F, 'F'.code, 'I'.code, 'H'.code, 0, 0))
        assertEquals(PkgKind.PS4, kind(0x7F, 'C'.code, 'N'.code, 'T'.code))
        assertEquals(PkgKind.UNKNOWN, kind(0x7F, 'E'.code, 'L'.code, 'F'.code))
        assertEquals(PkgKind.UNKNOWN, kind(0x7F, 'F'.code))
        assertEquals(PkgKind.UNKNOWN, PkgKind.of(File(temp.root, "missing.pkg")))
    }

    @Test fun installsUnderTheTitleId() {
        val entry = installer(Fake { writeGame(it); "" }).install(PkgKind.PS5, "p", 10, root) {}
        assertEquals("ASTRO BOT", entry.title)
        assertEquals("asset", File(root, "PPSA21567/data/deep/a.bin").readText())
        assertEquals(listOf("PPSA21567"), root.list()!!.toList())
    }

    @Test fun rejectsOtherPackagesAndMissingSpaceBeforeExtracting() {
        val never = Fake { fail("must not extract"); "" }
        fails(PkgError.PS4_PACKAGE) { installer(never).install(PkgKind.PS4, "p", 10, root) {} }
        fails(PkgError.NOT_A_PACKAGE) { installer(never).install(PkgKind.UNKNOWN, "p", 10, root) {} }
        fails(PkgError.NO_SPACE) { installer(never, free = 9).install(PkgKind.PS5, "p", 10, root) {} }
    }

    @Test fun stopsWhenTheExtractedSizeDoesNotFit() {
        val fake = Fake { totalBytes = 5_000; waitCancel() }
        fails(PkgError.NO_SPACE) { installer(fake).install(PkgKind.PS5, "p", 10, root) {} }
    }

    @Test fun stopsEarlyWhenTheGameIsAlreadyInstalled() {
        File(root, "PPSA21567").mkdirs()
        File(root, "PPSA21567/keep").writeText("mine")
        val fake = Fake { writeGame(it); waitCancel() }
        fails(PkgError.ALREADY_INSTALLED) { installer(fake).install(PkgKind.PS5, "p", 10, root) {} }
        assertEquals("mine", File(root, "PPSA21567/keep").readText())
    }

    @Test fun reportsProgressAndCancels() {
        val fake = Fake { totalBytes = 200; doneBytes = 50; waitCancel() }
        val job = installer(fake)
        val seen = mutableListOf<Int>()
        fails(PkgError.CANCELLED) {
            job.install(PkgKind.PS5, "p", 10, root) { seen += it.percent; if (it.percent == 25) job.cancel() }
        }
        assertTrue(seen.toString(), 25 in seen)
        assertEquals(-1, PkgProgress(5, 0, null).percent)
        assertEquals(100, PkgProgress(9, 5, null).percent)
    }

    @Test fun explainsExtractorFailures() {
        fails(PkgError.EXTRACTOR) { installer(Fake { "retail package" }).install(PkgKind.PS5, "p", 1, root) {} }
        fails(PkgError.EXTRACTOR) { installer(Fake { throw UnsatisfiedLinkError("x") }).install(PkgKind.PS5, "p", 1, root) {} }
        fails(PkgError.FILE_TOO_LARGE) { installer(Fake { "write: File too large (os error 27)" }).install(PkgKind.PS5, "p", 1, root) {} }
        fails(PkgError.NO_EBOOT) { installer(Fake { writeGame(it, eboot = false); "" }).install(PkgKind.PS5, "p", 1, root) {} }
        fails(PkgError.BAD_TITLE_ID) { installer(Fake { writeGame(it, id = "../x"); "" }).install(PkgKind.PS5, "p", 1, root) {} }
    }

    @Test fun movesFileByFileWhenTheVolumeRefusesFolderRenames() {
        val from = temp.newFolder("from")
        writeGame(from)
        val to = File(temp.root, "to")
        PkgInstaller.moveTree(File(from, "app0"), to) { _, _ -> false }
        assertEquals("asset", File(to, "data/deep/a.bin").readText())
        assertTrue(File(to, "eboot.bin").isFile)
    }
}
