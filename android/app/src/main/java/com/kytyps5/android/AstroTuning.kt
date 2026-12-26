package com.kytyps5.android

/**
 * Per-game choices that only Astro Bot (PPSA21567) has. Both change nothing in the game's files.
 * [foliage] is KYTY_ASTRO_FOLIAGE: 0 = the game's own shaders, 1 = without the write that only
 * feeds unread statistics (same picture), 2 = plants do not sway either.
 * [textures] is KYTY_TEX_MIP_SKIP: how many of the finest levels of large textures get no memory.
 */
data class AstroTuning(val foliage: Int = DEFAULT_FOLIAGE, val textures: Int = DEFAULT_TEXTURES) {
    fun args(titleId: String?): Array<String> = if (!supports(titleId)) emptyArray() else arrayOf(
        "--env", "KYTY_ASTRO_FOLIAGE=" + foliage.coerceIn(CHOICES),
        "--env", "KYTY_TEX_MIP_SKIP=" + textures.coerceIn(CHOICES),
    )

    companion object {
        const val DEFAULT_FOLIAGE = 1
        const val DEFAULT_TEXTURES = 0
        val CHOICES = 0..2
        fun supports(titleId: String?): Boolean = titleId.equals("PPSA21567", ignoreCase = true)
    }
}
