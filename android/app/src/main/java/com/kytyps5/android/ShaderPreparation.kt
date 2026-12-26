package com.kytyps5.android

import android.content.Context
import java.io.File
import java.io.IOException

/**
 * "Prepare shaders": the emulator translates everything earlier play recorded for one game and
 * compiles its pipelines, without starting the game. It reports through a small text file.
 */
object ShaderPreparation {
    /** Titles whose translated shaders are kept between runs (--prepared-shaders). */
    private val titles = setOf("PPSA21567")

    fun supports(titleId: String?): Boolean = titleId?.uppercase() in titles

    enum class State { PROGRAMS, PIPELINES, DONE, STOPPED, OFF }

    data class Progress(val state: State, val done: Int, val total: Int, val failed: Int) {
        val finished: Boolean get() = state >= State.DONE

        /** Both steps on one bar; the second one usually has more, but quicker, items. */
        val percent: Int get() {
            val part = if (total > 0) done.toLong() * 50 / total else 0L
            return when (state) {
                State.PROGRAMS -> part.toInt()
                State.PIPELINES -> 50 + part.toInt()
                else -> 100
            }.coerceIn(0, 100)
        }
    }

    /** Content written by WindowPrepareShaders: "<state> <done> <total> <failed>". */
    fun parse(text: String): Progress? {
        val words = text.trim().split(' ')
        if (words.size != 4) return null
        val state = State.entries.firstOrNull { it.name.equals(words[0], ignoreCase = true) } ?: return null
        val numbers = words.drop(1).map { it.toIntOrNull()?.takeIf { n -> n >= 0 } ?: return null }
        return Progress(state, numbers[0], numbers[1], numbers[2])
    }

    fun progressFile(context: Context) = File(context.filesDir, "shader-preparation.txt")
    private fun stopFile(context: Context) = File(progressFile(context).path + ".stop")

    fun begin(context: Context) {
        stopFile(context).delete()
        progressFile(context).delete()
    }

    fun requestStop(context: Context) {
        try {
            stopFile(context).createNewFile()
        } catch (_: IOException) {
            // The storage is full: nothing more can be prepared either.
        }
    }

    fun read(context: Context): Progress? = try {
        parse(progressFile(context).readText())
    } catch (_: IOException) {
        null
    }

    /** What a finished run achieved, once; null when there is nothing new to say. */
    fun takeResult(context: Context): String? {
        val file = progressFile(context)
        val progress = read(context) ?: return null
        file.delete()
        stopFile(context).delete()
        return when (progress.state) {
            State.DONE -> if (progress.done == 0) context.tr(NOTHING) else
                // "(0 failed)" reads like an error.
                context.tr("Shaders ready: %1\$s programs, %2\$s pipelines (%3\$s failed).",
                    progress.done, progress.total, progress.failed)
                    .let { if (progress.failed == 0) it.replace(Regex("\\s*[(（][^()（）]*[)）]"), "") else it }
            State.STOPPED -> context.tr("Preparation stopped. What is ready stays; the rest continues next time.")
            State.OFF -> context.tr("Shaders cannot be prepared for this game.")
            // The app was closed or the emulator ended early.
            State.PROGRAMS, State.PIPELINES ->
                context.tr("Preparation ended early. Press the button again to continue.")
        }
    }

    const val NOTHING = "Nothing to prepare yet. Play the game once; its shaders are recorded while you play."
}
