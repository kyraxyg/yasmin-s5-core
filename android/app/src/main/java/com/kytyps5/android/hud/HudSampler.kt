package com.kytyps5.android.hud

import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.os.BatteryManager
import android.os.SystemClock
import java.io.File

/** Reads the phone's load, memory and temperature. Call it from one background thread. */
class HudSampler(context: Context) {
    private val appContext = context.applicationContext
    private val sensors = SysfsSensors()
    private var previousCpu: Pair<Long, Long>? = null
    private var previousAppCpu: Pair<Long, Long>? = null

    fun describe(): String = sensors.describe()

    /** Forgets the previous CPU counters, so a pause does not count as load. */
    fun reset() {
        previousCpu = null
        previousAppCpu = null
    }

    fun sample(activeMode: HudMode, frame: FrameStats?): HudSample {
        if (activeMode == HudMode.MINIMAL) return HudSample(frames = frame)
        // Use the platform's battery reading in both temperature-bearing HUD modes.
        // Never substitute a CPU/GPU thermal zone when this reading is unavailable.
        val battery = appContext.registerReceiver(null, IntentFilter(Intent.ACTION_BATTERY_CHANGED))
        val level = battery?.getIntExtra(BatteryManager.EXTRA_LEVEL, -1) ?: -1
        val scale = battery?.getIntExtra(BatteryManager.EXTRA_SCALE, 100) ?: 100
        val temp = battery?.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, Int.MIN_VALUE) ?: Int.MIN_VALUE
        val status = battery?.getIntExtra(BatteryManager.EXTRA_STATUS, -1) ?: -1
        val systemCpu = if (activeMode == HudMode.FULL) cpuLoadPercent() else null
        val appCpu = if (activeMode == HudMode.FULL) appCpuLoadPercent() else null
        return HudSample(
            frames = frame,
            gpuLoadPercent = sensors.gpuLoadPercent(),
            cpuLoadPercent = systemCpu,
            appCpuLoadPercent = appCpu,
            memory = RealSensorFiles.read(PROC_MEMINFO)?.let(MemInfo::parse),
            appRssMiB = RealSensorFiles.read(PROC_STATUS)?.let(SysfsSensors::parseVmRssMiB),
            batteryPercent = if (level >= 0 && scale > 0) level * 100 / scale else null,
            batteryTempC = SysfsSensors.batteryTemperatureC(temp),
            batteryCharging = status == BatteryManager.BATTERY_STATUS_CHARGING || status == BatteryManager.BATTERY_STATUS_FULL,
        )
    }

    /** Percentage of non-idle CPU time across all cores since the previous refresh. */
    private fun cpuLoadPercent(): Int? {
        val line = RealSensorFiles.read("/proc/stat")?.lineSequence()?.firstOrNull() ?: return null
        val values = line.split(Regex("\\s+")).drop(1).mapNotNull(String::toLongOrNull)
        if (values.size < 4) return null
        // guest/guest_nice are already included in user/nice.
        val total = values.take(8).sum()
        val idle = values[3] + (values.getOrNull(4) ?: 0L)
        val previous = previousCpu
        previousCpu = total to idle
        if (previous == null) return null
        val delta = total - previous.first
        return if (delta > 0L) (((delta - (idle - previous.second)) * 100) / delta).toInt().coerceIn(0, 100)
            else null
    }

    private fun appCpuLoadPercent(): Int? {
        val now = SystemClock.elapsedRealtime()
        val cpu = android.os.Process.getElapsedCpuTime()
        val previous = previousAppCpu
        previousAppCpu = now to cpu
        return previous?.let { HudFormatter.appCpuPercent(cpu - it.second, now - it.first,
            Runtime.getRuntime().availableProcessors()) }
    }

    private companion object {
        val PROC_STATUS = File("/proc/self/status").path
        val PROC_MEMINFO = File("/proc/meminfo").path
    }
}
