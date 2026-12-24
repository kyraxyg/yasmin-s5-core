package com.kytyps5.android.debug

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
        assertTrue(DebugConfig.envKeys.containsAll(listOf("KYTY_HLE_TRACE", "KYTY_GPU_BREADCRUMBS")))
    }

    @Test fun gameSettingsWinAndFlagsAreNotRepeated() {
        val perf = DebugConfig(DebugLevel.PERFORMANCE, dumpShaders = true)
        val merged = perf.mergeEnv(arrayOf("KYTY_GPU_TIMER=0"))
        assertEquals(listOf("KYTY_GPU_TIMER=0"), merged.filter { it.startsWith("KYTY_GPU_TIMER=") })
        assertArrayEquals(arrayOf("--perf-stats", "--dump-shaders", "/s"), perf.args(emptyArray(), "/s"))
        assertEquals(0, perf.args(arrayOf("--perf-stats", "--dump-shaders", "/x"), "/s").size)
    }

    @Test fun parsesAdbCommands() {
        assertEquals(DebugCommand.Status, DebugCommand.parse(null, null))
        assertEquals(DebugCommand.SetLevel(DebugLevel.PERFORMANCE), DebugCommand.parse("level", "PERF"))
        assertEquals(DebugCommand.Live("skip=2b3be82b\nmarks=1\n"), DebugCommand.parse("live", "skip=2b3be82b; marks=1"))
        assertEquals(DebugCommand.Shaders(false), DebugCommand.parse("shaders", "off"))
        for ((c, v) in listOf("level" to "loud", "shaders" to null, "boom" to "", "live" to "x".repeat(5000)))
            assertTrue(c, DebugCommand.parse(c, v) is DebugCommand.Invalid)
    }
}
