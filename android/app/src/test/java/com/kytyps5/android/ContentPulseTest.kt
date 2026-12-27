package com.kytyps5.android

import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class ContentPulseTest {
    @Test
    fun pulsesOnlyWhileFramesAdvance() {
        val gate = ContentPulse.Gate(everyMs = 1500)
        assertFalse(gate.pulse(null, 0))
        assertFalse(gate.pulse("", 0))
        assertTrue(gate.pulse("frame 1", 0))
        assertFalse(gate.pulse("frame 2", 1000))
        assertTrue(gate.pulse("frame 3", 1500))
        // The game hangs or shows a still picture: no pulse, the protection may start.
        for (t in 2000L..60000L step 1000L) assertFalse(gate.pulse("frame 3", t))
        assertTrue(gate.pulse("frame 4", 61000))
    }
}
