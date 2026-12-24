package com.kytyps5.android

import android.content.Context
import android.view.View
import android.view.ViewGroup
import android.widget.FrameLayout

/** Children in a row, continued on the next line when the width runs out. */
class FlowLayout(context: Context, private val gapPx: Int, private val alignEnd: Boolean = false) : ViewGroup(context) {
    private class Line(val views: List<View>, val width: Int, val height: Int)

    private fun lines(available: Int): List<Line> {
        val lines = mutableListOf<Line>()
        var row = mutableListOf<View>()
        var width = 0
        fun close() {
            if (row.isNotEmpty()) lines += Line(row, width, row.maxOf { it.measuredHeight })
            row = mutableListOf()
            width = 0
        }
        for (index in 0 until childCount) {
            val view = getChildAt(index)
            if (view.visibility == GONE) continue
            if (row.isNotEmpty() && width + gapPx + view.measuredWidth > available) close()
            width += view.measuredWidth + if (row.isEmpty()) 0 else gapPx
            row += view
        }
        close()
        return lines
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        val limited = MeasureSpec.getMode(widthMeasureSpec) != MeasureSpec.UNSPECIFIED
        val available = if (limited) MeasureSpec.getSize(widthMeasureSpec) - paddingLeft - paddingRight else Int.MAX_VALUE
        val childWidth = if (limited) MeasureSpec.makeMeasureSpec(available.coerceAtLeast(0), MeasureSpec.AT_MOST) else
            MeasureSpec.makeMeasureSpec(0, MeasureSpec.UNSPECIFIED)
        for (index in 0 until childCount) {
            val view = getChildAt(index)
            if (view.visibility != GONE) view.measure(
                getChildMeasureSpec(childWidth, 0, view.layoutParams.width),
                getChildMeasureSpec(MeasureSpec.makeMeasureSpec(0, MeasureSpec.UNSPECIFIED), 0, view.layoutParams.height))
        }
        val lines = lines(available)
        val width = (lines.maxOfOrNull { it.width } ?: 0) + paddingLeft + paddingRight
        val height = lines.sumOf { it.height } + gapPx * (lines.size - 1).coerceAtLeast(0) + paddingTop + paddingBottom
        setMeasuredDimension(resolveSize(width, widthMeasureSpec), resolveSize(height, heightMeasureSpec))
    }

    override fun onLayout(changed: Boolean, left: Int, top: Int, right: Int, bottom: Int) {
        val available = width - paddingLeft - paddingRight
        var y = paddingTop
        for (line in lines(available)) {
            var x = paddingLeft + if (alignEnd) (available - line.width).coerceAtLeast(0) else 0
            for (view in line.views) {
                val offset = y + (line.height - view.measuredHeight) / 2
                view.layout(x, offset, x + view.measuredWidth, offset + view.measuredHeight)
                x += view.measuredWidth + gapPx
            }
            y += line.height + gapPx
        }
    }
}

/** Equal columns, as many as fit; every row is as high as its highest card. */
class CardGrid(context: Context, private val minColumnPx: Int, private val gapPx: Int) : ViewGroup(context) {
    private var columns = MIN_COLUMNS

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        val width = MeasureSpec.getSize(widthMeasureSpec)
        columns = columnsFor(width, minColumnPx)
        val cell = MeasureSpec.makeMeasureSpec(
            ((width - gapPx * (columns - 1)) / columns).coerceAtLeast(0), MeasureSpec.EXACTLY)
        var height = 0
        for (row in (0 until childCount).chunked(columns)) {
            val views = row.map(::getChildAt)
            views.forEach { it.measure(cell, MeasureSpec.makeMeasureSpec(0, MeasureSpec.UNSPECIFIED)) }
            val rowHeight = views.maxOf { it.measuredHeight }
            views.forEach { it.measure(cell, MeasureSpec.makeMeasureSpec(rowHeight, MeasureSpec.EXACTLY)) }
            height += rowHeight + if (row.first() == 0) 0 else gapPx
        }
        setMeasuredDimension(width, resolveSize(height, heightMeasureSpec))
    }

    override fun onLayout(changed: Boolean, left: Int, top: Int, right: Int, bottom: Int) {
        var y = 0
        for (row in (0 until childCount).chunked(columns)) {
            row.forEachIndexed { column, index ->
                val view = getChildAt(index)
                val x = column * (view.measuredWidth + gapPx)
                view.layout(x, y, x + view.measuredWidth, y + view.measuredHeight)
            }
            y += getChildAt(row.first()).measuredHeight + gapPx
        }
    }

    companion object {
        const val MIN_COLUMNS = 2
        const val MAX_COLUMNS = 7

        fun columnsFor(width: Int, minColumn: Int): Int = (width / minColumn).coerceIn(MIN_COLUMNS, MAX_COLUMNS)
    }
}

/** As high as it is wide. */
class SquareLayout(context: Context) : FrameLayout(context) {
    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) =
        super.onMeasure(widthMeasureSpec, MeasureSpec.makeMeasureSpec(MeasureSpec.getSize(widthMeasureSpec), MeasureSpec.EXACTLY))
}

/** Takes its height from the last child and stretches the others behind it. */
class BackdropLayout(context: Context) : FrameLayout(context) {
    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        val content = getChildAt(childCount - 1)
        val width = MeasureSpec.getSize(widthMeasureSpec)
        content.measure(MeasureSpec.makeMeasureSpec(width, MeasureSpec.EXACTLY),
            MeasureSpec.makeMeasureSpec(0, MeasureSpec.UNSPECIFIED))
        setMeasuredDimension(width, content.measuredHeight)
        for (index in 0 until childCount - 1) getChildAt(index).measure(
            MeasureSpec.makeMeasureSpec(width, MeasureSpec.EXACTLY),
            MeasureSpec.makeMeasureSpec(content.measuredHeight, MeasureSpec.EXACTLY))
    }
}
