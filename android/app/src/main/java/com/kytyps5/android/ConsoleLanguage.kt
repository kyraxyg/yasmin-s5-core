package com.kytyps5.android

import java.util.Locale

/**
 * The PS5 system language a game reads at start (`--console-language`). The position in [tags] is
 * the console's own number; src/common/localization.cpp has the same order.
 */
object ConsoleLanguage {
    val tags = listOf(
        "ja-JP", "en-US", "fr-FR", "es-ES", "de-DE", "it-IT", "nl-NL", "pt-PT",
        "ru-RU", "ko-KR", "zh-Hant", "zh-Hans", "fi-FI", "sv-SE", "da-DK", "no-NO",
        "pl-PL", "pt-BR", "en-GB", "tr-TR", "es-419", "ar-AE", "fr-CA", "cs-CZ",
        "hu-HU", "el-GR", "ro-RO", "th-TH", "vi-VN", "id-ID")
    const val FLAG = "--console-language"
    private const val ENGLISH = 1

    /** The console language closest to [locale]; English when the console has none for it. */
    fun forLocale(locale: Locale): Int {
        val language = when (locale.language) {
            "nb", "nn" -> "no"
            "in" -> "id" // the old code Android still reports
            else -> locale.language
        }
        if (language == "zh") {
            val traditional = locale.script == "Hant" ||
                (locale.script.isEmpty() && locale.country in setOf("TW", "HK", "MO"))
            return tags.indexOf(if (traditional) "zh-Hant" else "zh-Hans")
        }
        val exact = tags.indexOf("$language-${locale.country}")
        if (exact >= 0) return exact
        if (language == "es" && locale.country.isNotEmpty()) return tags.indexOf("es-419")
        return tags.indexOfFirst { it.substringBefore('-') == language }.takeIf { it >= 0 } ?: ENGLISH
    }

    /** The user's stored choice, or the language of the launcher ([auto]) when there is none. */
    fun resolve(stored: String?, auto: Locale): Int = tags.indexOf(stored).takeIf { it >= 0 } ?: forLocale(auto)

    fun label(tag: String): String = Locale.forLanguageTag(tag).let { locale ->
        locale.getDisplayName(locale).replaceFirstChar { it.titlecase(locale) }
    }
}
