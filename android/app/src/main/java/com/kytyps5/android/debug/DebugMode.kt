package com.kytyps5.android.debug

/**
 * Optional diagnostic levels. OFF adds nothing to the launch. Every other level writes a session
 * folder that is readable from a file manager and from adb. All switches are existing emulator ones.
 */
enum class DebugLevel(val storageValue: String, val label: String, val description: String) {
    OFF("off", "Debug: off", "No extra logging. Use this to play and to measure performance."),
    BASIC("basic", "Debug: basic", "Saves the emulator log, FPS timeline and memory report. Small cost."),
    PERFORMANCE("perf", "Debug: performance", "Basic, plus CPU and GPU timings. Finds what makes a scene slow; lowers FPS a little."),
    GPU_CRASH("gpu", "Debug: GPU crash", "For \"GPU device lost\". Records the exact GPU work that stopped; much slower, so not for measuring FPS."),
    CALLS("calls", "Debug: system calls", "Basic, plus the first calls of every system function. For games that do not boot or hang; slow."),
    FULL("full", "Debug: everything", "Performance and system calls together. Slowest, with the largest logs.");

    val basic: Boolean get() = this != OFF
    val performance: Boolean get() = this == PERFORMANCE || this == FULL
    /** Both need the emulator's performance counters: it only times and marks GPU work with them on. */
    val perfStats: Boolean get() = performance || this == GPU_CRASH
    val calls: Boolean get() = this == CALLS || this == FULL

    companion object {
        fun fromStorage(value: String?): DebugLevel? =
            entries.firstOrNull { it.storageValue.equals(value?.trim(), ignoreCase = true) }
    }
}

data class DebugConfig(val level: DebugLevel = DebugLevel.OFF, val dumpShaders: Boolean = false) {
    val active: Boolean get() = level != DebugLevel.OFF

    /** KEY=VALUE lines. */
    fun env(): List<String> = buildList {
        if (level.basic) {
            add("KYTY_MEM_REPORT=1")
            add("KYTY_LIVE_KNOBS=1")
        }
        if (level.performance) {
            add("KYTY_GPU_TIMER=1")
            add("KYTY_PERF_GPU_TOP=30")
            add("KYTY_PERF_STACKS=60")
            add("KYTY_FAULT_TRACE=1")
            add("KYTY_SUBMIT_STATS=1")
            add("KYTY_UPLOAD_STATS=1")
            add("KYTY_RP_STATS=1")
            add("KYTY_UPSCALE_PROBE=1")
        }
        if (level == DebugLevel.GPU_CRASH) {
            add("KYTY_GPU_TIMER=1")
            // A full barrier after every GPU region: finds the faulty one, but distorts every timing.
            add("KYTY_GPU_BREADCRUMBS=1")
        }
        if (level.calls) {
            add("KYTY_HLE_TRACE=1")
            add("KYTY_HLE_TRACE_LIMIT=16")
        }
    }

    /** The game's own variables win over the debug level's. */
    fun mergeEnv(lines: Array<String>?): Array<String> {
        val own = lines.orEmpty()
        val keys = own.map { it.substringBefore('=').trim() }.toSet()
        return (env().filter { it.substringBefore('=') !in keys } + own).toTypedArray()
    }

    /** Emulator flags, leaving out the ones [present] already has. */
    fun args(present: Array<String>, shaderFolder: String): Array<String> = buildList {
        if (level.perfStats && "--perf-stats" !in present) add("--perf-stats")
        if (active && dumpShaders && "--dump-shaders" !in present) {
            add("--dump-shaders")
            add(shaderFolder)
        }
    }.toTypedArray()

    companion object {
        /** Every variable a level can set: cleared before each launch so none outlives its session. */
        val envKeys: Set<String> =
            DebugLevel.entries.flatMap { DebugConfig(it).env() }.map { it.substringBefore('=') }.toSet()
    }
}

/** Requests that adb sends to [DebugReceiver]; parsing is separate so it can be tested. */
sealed interface DebugCommand {
    data object Status : DebugCommand
    data object Games : DebugCommand
    data object Export : DebugCommand
    data class SetLevel(val level: DebugLevel) : DebugCommand
    data class Shaders(val on: Boolean) : DebugCommand
    data class Live(val text: String) : DebugCommand
    data class Invalid(val reason: String) : DebugCommand

    companion object {
        const val MAX_LIVE = 4000

        /** One knob per line, the way the emulator reads them. */
        fun knobs(value: String?): String = value.orEmpty().split(';', '\n').map { it.trim() }
            .filter { it.isNotEmpty() }.joinToString("\n", postfix = "\n")

        fun parse(command: String?, value: String?): DebugCommand = when (command?.lowercase()) {
            null, "", "status" -> Status
            "games" -> Games
            "export" -> Export
            "level" -> DebugLevel.fromStorage(value)?.let(::SetLevel)
                ?: Invalid("level must be one of " + DebugLevel.entries.joinToString { it.storageValue })
            "shaders" -> when (value?.lowercase()) {
                "on", "1" -> Shaders(true)
                "off", "0" -> Shaders(false)
                else -> Invalid("shaders must be on or off")
            }
            // ';' separates knobs because adb shell makes line breaks awkward.
            "live" -> knobs(value).let {
                    if (it.length > MAX_LIVE) Invalid("live text is longer than $MAX_LIVE bytes") else Live(it)
                }
            else -> Invalid("unknown command $command; use status, games, level, shaders, live or export")
        }
    }
}
