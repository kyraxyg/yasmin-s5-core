package com.kytyps5.android.debug

import com.kytyps5.android.Diagnostics
import com.kytyps5.android.hud.FrameStats
import com.kytyps5.android.hud.HudSample
import org.junit.Assert.*
import org.junit.Test

class DebugModeTest {
    @Test fun offAddsNothing() {
        val off = DebugConfig(DebugLevel.OFF, dumpShaders = true)
        assertEquals(emptyList<String>(), off.env())
        assertEquals(0, off.args(emptyArray(), "/s").size)
        assertArrayEquals(arrayOf("A=1"), off.mergeEnv(arrayOf("A=1")))
        assertEquals(0, off.mergeEnv(null).size)
    }

    @Test fun levelsAddUp() {
        fun env(level: DebugLevel) = DebugConfig(level).env().toSet()
        assertTrue(env(DebugLevel.PERFORMANCE).containsAll(env(DebugLevel.BASIC)))
        assertFalse("KYTY_HLE_TRACE=1" in env(DebugLevel.PERFORMANCE))
        assertFalse("KYTY_GPU_TIMER=1" in env(DebugLevel.CALLS))
        assertEquals(env(DebugLevel.FULL), env(DebugLevel.PERFORMANCE) + env(DebugLevel.CALLS))
        // The barriers behind the breadcrumbs would distort every measurement.
        for (level in DebugLevel.entries)
            assertEquals(level.name, level == DebugLevel.GPU_CRASH, "KYTY_GPU_BREADCRUMBS=1" in env(level))
        // The emulator only creates its GPU timer, and with it the breadcrumbs, under --perf-stats.
        assertArrayEquals(arrayOf("--perf-stats"), DebugConfig(DebugLevel.GPU_CRASH).args(emptyArray(), "/s"))
        assertEquals(0, DebugConfig(DebugLevel.BASIC).args(emptyArray(), "/s").size)
        assertTrue(DebugConfig.envKeys.containsAll(listOf("KYTY_HLE_TRACE", "KYTY_GPU_BREADCRUMBS")))
    }

    @Test fun gameSettingsWinAndFlagsAreNotRepeated() {
        val perf = DebugConfig(DebugLevel.PERFORMANCE, dumpShaders = true)
        val merged = perf.mergeEnv(arrayOf("KYTY_GPU_TIMER=0"))
        assertEquals(listOf("KYTY_GPU_TIMER=0"), merged.filter { it.startsWith("KYTY_GPU_TIMER=") })
        assertArrayEquals(arrayOf("--perf-stats", "--dump-shaders", "/s"), perf.args(emptyArray(), "/s"))
        assertEquals(0, perf.args(arrayOf("--perf-stats", "--dump-shaders", "/x"), "/s").size)
    }

    @Test fun adbOverridesWinOnlyInADebugSession() {
        val lines = listOf("TU_DEBUG=sysmem", "--render-scale 0.25", "--gpu-turbo")
        assertEquals(DebugCommand.Overrides(lines), DebugCommand.parse("env", lines.joinToString("; ")))
        assertTrue(DebugCommand.parse("env", "rm -rf") is DebugCommand.Invalid)
        val base = arrayOf("--render-scale", "0.5", "--gpu-turbo", "--env", "TU_DEBUG=gmem")
        val on = DebugConfig(DebugLevel.BASIC, overrides = lines)
        assertArrayEquals(arrayOf("--gpu-turbo", "--env", "TU_DEBUG=gmem", "--render-scale", "0.25", "--env", "TU_DEBUG=sysmem"),
            on.override(base))
        assertEquals(listOf("TU_DEBUG=sysmem"), on.mergeEnv(arrayOf("TU_DEBUG=gmem")).filter { it.startsWith("TU_") })
        val off = DebugConfig(DebugLevel.OFF, overrides = lines)
        assertArrayEquals(base, off.override(base))
        assertArrayEquals(arrayOf("A=1"), off.mergeEnv(arrayOf("A=1")))
    }

    @Test fun parsesAdbCommands() {
        assertEquals(DebugCommand.Status, DebugCommand.parse(null, null))
        assertEquals(DebugCommand.SetLevel(DebugLevel.PERFORMANCE), DebugCommand.parse("level", "PERF"))
        assertEquals(DebugCommand.Live("skip=2b3be82b\nmarks=1\n"), DebugCommand.parse("live", "skip=2b3be82b; marks=1"))
        assertEquals(DebugCommand.Shaders(false), DebugCommand.parse("shaders", "off"))
        for ((c, v) in listOf("level" to "loud", "shaders" to null, "boom" to "", "live" to "x".repeat(5000)))
            assertTrue(c, DebugCommand.parse(c, v) is DebugCommand.Invalid)
    }

    @Test fun timelineBecomesASummary() {
        fun row(second: Int, fps: Double?, temp: Float, note: String = "") = TimelineFormat.line(1000L * second,
            HudSample(frames = fps?.let { FrameStats(second.toLong(), it) }, batteryTempC = temp), 2, note)
        val rows = (0 until 100).map { row(it, if (it < 10) 2.0 else 10.0, 30f + it / 10f) } +
            row(100, 1.0, 41.5f, "mark-1, slow") + row(101, null, 40f)
        val csv = (listOf(TimelineFormat.HEADER) + rows).joinToString("\n")
        assertEquals(12, TimelineFormat.HEADER.split(',').size)
        assertTrue(rows.all { it.split(',').size == 12 })
        val summary = SessionSummary.of(csv, "x\nGPU fatal: GPU device lost: vkWaitSemaphores failed")!!
        assertEquals(101, summary.seconds)
        assertEquals(9.2, summary.averageFps!!, 0.001)
        assertEquals(2.0, summary.lowFps!!, 0.001)
        assertEquals(41.5, summary.maxTempC!!, 0.001)
        assertTrue(summary.gpuLost)
        assertNull(SessionSummary.of(TimelineFormat.HEADER, ""))
    }

    @Test fun longLogsKeepTheirEnd() {
        val file = java.io.File.createTempFile("log", null)
        try {
            file.writeText("start" + "x".repeat(10_000) + "GPU fatal")
            fun copy(max: Long) = java.io.ByteArrayOutputStream().also { Diagnostics.copyEnds(file, it, max) }.toString()
            assertEquals(file.readText(), copy(20_000))
            val cut = copy(1000)
            assertTrue(cut.startsWith("start") && cut.endsWith("GPU fatal") && "left out" in cut)
            assertTrue(cut.length < 1100)
        } finally {
            file.delete()
        }
    }

    @Test fun onlyReportsCanBeShared() {
        assertTrue(ReportProvider.NAME.matches("YasminS5-diagnostics-20261225-101112.zip"))
        for (name in listOf("live.log", "../x.zip", "YasminS5-diagnostics-20261225-101112.zip/.."))
            assertFalse(name, ReportProvider.NAME.matches(name))
    }
}
