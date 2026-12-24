package com.kytyps5.android

import org.junit.Assert.assertEquals
import org.junit.Test

class CardGridTest {
    @Test fun columnsFollowTheWidthWithinTheirLimits() {
        assertEquals(CardGrid.MIN_COLUMNS, CardGrid.columnsFor(0, 140))
        assertEquals(CardGrid.MIN_COLUMNS, CardGrid.columnsFor(300, 140))
        assertEquals(4, CardGrid.columnsFor(693, 140))
        assertEquals(CardGrid.MAX_COLUMNS, CardGrid.columnsFor(4000, 140))
    }
}
