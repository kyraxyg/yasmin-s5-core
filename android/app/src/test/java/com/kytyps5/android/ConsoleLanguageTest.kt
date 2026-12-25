package com.kytyps5.android

import java.io.File
import java.util.Locale
import org.junit.Assert.assertEquals
import org.junit.Test

class ConsoleLanguageTest {
    private fun of(tag: String) = ConsoleLanguage.tags[ConsoleLanguage.forLocale(Locale.forLanguageTag(tag))]

    @Test fun numbersMatchTheEmulator() {
        val source = File("../../src/common/localization.cpp").readText().substringAfter("Locales = {").substringBefore("};")
        assertEquals(Regex("\"([^\"]+)\"").findAll(source).map { it.groupValues[1] }.toList(), ConsoleLanguage.tags)
        assertEquals("Turkish is 19 on the console", 19, ConsoleLanguage.tags.indexOf("tr-TR"))
    }

    @Test fun findsTheClosestLanguage() {
        for ((phone, console) in listOf("tr" to "tr-TR", "tr-CY" to "tr-TR", "en" to "en-US", "en-GB" to "en-GB",
            "pt-BR" to "pt-BR", "pt" to "pt-PT", "es" to "es-ES", "es-MX" to "es-419", "fr-CA" to "fr-CA",
            "zh-CN" to "zh-Hans", "zh-TW" to "zh-Hant", "zh-Hans-HK" to "zh-Hans", "nb-NO" to "no-NO",
            "id" to "id-ID", "eo" to "en-US")) assertEquals(phone, console, of(phone))
    }

    @Test fun anExplicitChoiceWins() {
        assertEquals(19, ConsoleLanguage.resolve("tr-TR", Locale.ENGLISH))
        assertEquals(4, ConsoleLanguage.resolve(null, Locale.GERMANY))
        assertEquals(4, ConsoleLanguage.resolve("gone", Locale.GERMANY))
    }
}
