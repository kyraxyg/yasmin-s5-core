package com.kytyps5.android

import android.content.res.ColorStateList
import android.graphics.Color
import android.graphics.drawable.Drawable
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.RippleDrawable

/** Rounded backgrounds shared by the launcher screens. */
object Surfaces {
    /** Readable on every panel colour; replaces translucent grey text. */
    val SECONDARY_TEXT = Color.rgb(156, 177, 199)

    fun rounded(color: Int, radiusPx: Float, strokePx: Int = 0, strokeColor: Int = 0) = GradientDrawable().apply {
        cornerRadius = radiusPx
        setColor(color)
        if (strokePx > 0) setStroke(strokePx, strokeColor)
    }

    /** Shows touch, and the focus of a gamepad or keyboard, on top of [content]. */
    fun pressable(content: Drawable): Drawable =
        RippleDrawable(ColorStateList.valueOf(Color.argb(96, 120, 219, 255)), content, null)
}
