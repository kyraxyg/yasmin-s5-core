package com.kytyps5.android

import org.junit.Assert.*
import org.junit.Test

class ShaderPreparationTest {
    @Test fun readsEveryStateTheEmulatorWrites() {
        assertEquals(ShaderPreparation.Progress(ShaderPreparation.State.PROGRAMS, 3, 10, 1),
            ShaderPreparation.parse("programs 3 10 1\n"))
        for (state in listOf("programs", "pipelines", "done", "stopped", "off"))
            assertNotNull(state, ShaderPreparation.parse("$state 0 0 0"))
        for (bad in listOf("", "done", "done 1 2", "done 1 2 x", "done -1 2 3", "other 1 2 3"))
            assertNull(bad, ShaderPreparation.parse(bad))
    }

    @Test fun percentCoversBothSteps() {
        fun percent(text: String) = ShaderPreparation.parse(text)!!.percent
        assertEquals(0, percent("programs 0 0 0"))
        assertEquals(25, percent("programs 5 10 0"))
        assertEquals(75, percent("pipelines 5 10 0"))
        assertEquals(100, percent("done 10 10 0"))
    }

    @Test fun onlyAstroBotKeepsTranslatedShaders() {
        fun args(title: String?) = LaunchArgs.forGame("/g", Resolution.HD_720, titleId = title).toList()
        val astro = args("ppsa21567")
        assertEquals("1", astro[astro.indexOf(LaunchArgs.FLAG_PREPARED_SHADERS) + 1])
        for (title in listOf("PPSA01341", "PPSA21564", "PPSA23566", null))
            assertFalse(LaunchArgs.FLAG_PREPARED_SHADERS in args(title))
    }
}
