// SPDX-License-Identifier: GPL-2.0-or-later

package org.dolphinemu.dolphinemu.utils

import android.app.ActivityManager
import android.app.ApplicationExitInfo
import android.content.Context
import android.os.Build
import android.os.Process
import android.os.SystemClock
import android.util.Log
import androidx.core.content.edit
import androidx.preference.PreferenceManager
import org.dolphinemu.dolphinemu.R
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/**
 * Prime Recomp: why the app's last run ended, when it ended badly. Android keeps the reason a process ended (crash, native crash,
 * not responding, killed for memory) with a trace; a device that froze and was switched off leaves no reason, but leaves the
 * marker a running game writes. At the next start an unexpected end goes into Logs/prime_recomp_crashes.txt, with the end of that
 * run's status log (the core keeps the last runs' logs as prime_recomp.N.txt, and writes a CRASH line itself on a fatal fault).
 */
object PrimeCrashReport {
    private const val MARKER = "prime_recomp_session.txt"
    private const val REPORT = "prime_recomp_crashes.txt"
    private const val JAVA_CRASH = "prime_recomp_java_crash.txt"
    private const val TOMBSTONE = "prime_recomp_tombstone.pb"
    private const val STATUS = "prime_recomp.txt"
    private const val KEY_CHECKED = "prime_exit_checked"
    private const val MAX_REPORT = 512 * 1024
    private const val MAX_TRACE = 256 * 1024
    private const val STATUS_LINES = 60

    private var checked = false
    private var pending: Report? = null // found, not yet seen by the player (the start screen may be recreated meanwhile)

    /** An unexpected end of the last run: a short reason for the player, and the whole entry written to the report */
    class Report(val reason: String, val text: String)

    private fun logs(context: Context): File? =
        DirectoryInitialization.getUserDirectoryPath(context)?.let { File(it, "Logs") }

    private fun now() = SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.US).format(Date())

    /** A game starts (EmulationActivity) */
    fun sessionStarted(context: Context) {
        try {
            val dir = logs(context) ?: return
            dir.mkdirs()
            File(dir, MARKER).writeText("${System.currentTimeMillis()} ${Process.myPid()} ${now()}\n")
        } catch (_: Exception) {
        }
    }

    /** The game was left normally */
    fun sessionEnded(context: Context) {
        logs(context)?.let { File(it, MARKER).delete() }
    }

    /** The player saw the report (closed its window) */
    @Synchronized
    fun seen() {
        pending = null
    }

    /** A Java/Kotlin crash: its stack goes into a file before Android's own handling (which ends the process) */
    fun installJavaHandler(context: Context) {
        val app = context.applicationContext
        val previous = Thread.getDefaultUncaughtExceptionHandler()
        Thread.setDefaultUncaughtExceptionHandler { thread, e ->
            try {
                logs(app)?.let { File(it, JAVA_CRASH).writeText("${now()}  thread ${thread.name}\n${Log.getStackTraceString(e)}") }
            } catch (_: Throwable) {
            }
            previous?.uncaughtException(thread, e)
        }
    }

    /**
     * Once per process, from the start screen (not on the main thread: it reads files and Android's records). Returns the report
     * if the last run ended unexpectedly (it is also added to the report file then), else null. Later calls return the same report
     * until [seen].
     */
    @Synchronized
    fun checkLastRun(context: Context): Report? {
        if (checked)
            return pending
        checked = true
        val dir = logs(context) ?: return null
        val prefs = PreferenceManager.getDefaultSharedPreferences(context)
        val since = prefs.getLong(KEY_CHECKED, -1L)
        val exits = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            try {
                context.getSystemService(ActivityManager::class.java)
                    .getHistoricalProcessExitReasons(context.packageName, 0, 16)
            } catch (_: Exception) {
                emptyList()
            }
        } else {
            emptyList()
        }
        // the newest record seen (Android's own times, not this device's clock now: a clock set back would hide later records)
        prefs.edit { putLong(KEY_CHECKED, maxOf(since, exits.maxOfOrNull { it.timestamp } ?: 0L)) }

        val marker = File(dir, MARKER)
        val markerTime = try {
            marker.readText().trim().split(' ').firstOrNull()?.toLongOrNull()
        } catch (_: Exception) {
            null
        }
        marker.delete()
        if (since < 0 && markerTime == null)
            return null // the first start with this check: older ends are not this app's to explain

        val recent = exits.filter { it.timestamp > since }.sortedBy { it.timestamp }
        // how the last run ended: an older crash followed by a normal end is not reported
        val bad = recent.lastOrNull()?.takeIf(::unexpected)
        val entry = StringBuilder()
        val short: String
        when {
            bad != null -> {
                short = context.getString(shortReason(bad.reason))
                entry.append("ended: ").append(reasonName(bad.reason))
                    .append(" at ").append(SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.US).format(Date(bad.timestamp)))
                    .append('\n')
                entry.append("description: ").append(bad.description ?: "-").append('\n')
                entry.append("status ").append(bad.status).append(", importance ").append(bad.importance)
                    .append(", pss ").append(bad.pss / 1024).append(" MB, rss ").append(bad.rss / 1024).append(" MB\n")
                if (markerTime != null)
                    entry.append("a game was running (since ")
                        .append(SimpleDateFormat("HH:mm:ss", Locale.US).format(Date(markerTime))).append(")\n")
                addTrace(dir, bad, entry)
            }

            // a game was running and Android has no word on how it ended
            markerTime != null && recent.none { it.timestamp >= markerTime } -> {
                val bootTime = System.currentTimeMillis() - SystemClock.elapsedRealtime()
                val restarted = markerTime < bootTime
                short = context.getString(if (restarted) R.string.prime_crash_restarted else R.string.prime_crash_unknown)
                entry.append(
                    if (restarted) "ended: the device restarted while a game was running (froze and was switched off, or lost power)\n"
                    else "ended: without a record while a game was running\n"
                )
                entry.append("game started ").append(SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.US).format(Date(markerTime)))
                    .append(", device started ").append(SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.US).format(Date(bootTime)))
                    .append('\n')
            }

            else -> return null
        }

        // the end of that run's status log (prime_recomp.txt until the next game starts, then prime_recomp.1.txt)
        val status = File(dir, STATUS)
        if (status.exists()) {
            val lines = try {
                status.readLines()
            } catch (_: Exception) {
                emptyList()
            }
            entry.append("last ").append(minOf(STATUS_LINES, lines.size)).append(" lines of ").append(STATUS)
                .append(" (whole file: ").append(STATUS).append(", later prime_recomp.1.txt):\n")
            lines.takeLast(STATUS_LINES).forEach { entry.append("  ").append(it).append('\n') }
            lines.filter { it.startsWith("CRASH") }.takeLast(3).forEach { entry.append("crash line: ").append(it).append('\n') }
        }
        val text = header() + entry
        write(dir, text)
        pending = Report(short, text)
        return pending
    }

    private fun addTrace(dir: File, exit: ApplicationExitInfo, entry: StringBuilder) {
        if (exit.reason == ApplicationExitInfo.REASON_CRASH) {
            val java = File(dir, JAVA_CRASH)
            if (java.exists() && java.lastModified() >= exit.timestamp - 60_000)
                entry.append("stack:\n").append(java.readText().take(MAX_TRACE)).append('\n')
        }
        val bytes = try {
            exit.traceInputStream?.use { it.readBytes() }
        } catch (_: Exception) {
            null
        } ?: return
        if (exit.reason == ApplicationExitInfo.REASON_CRASH_NATIVE) {
            // a tombstone (protobuf on Android 12+): kept as it is, for reading on a PC
            File(dir, TOMBSTONE).writeBytes(bytes)
            entry.append("native trace: ").append(TOMBSTONE).append(" (").append(bytes.size).append(" bytes)\n")
        } else {
            entry.append("trace:\n").append(String(bytes).take(MAX_TRACE)).append('\n')
        }
    }

    /** Appends an entry; the file keeps its newest half when it gets big */
    private fun write(dir: File, entry: String) {
        try {
            dir.mkdirs()
            val file = File(dir, REPORT)
            if (file.length() > MAX_REPORT) {
                val old = file.readText()
                file.writeText(old.substring(old.length / 2))
            }
            file.appendText(entry + "\n")
        } catch (_: Exception) {
        }
    }

    private fun header() = "=== ${now()}  Prime Recomp ${Build.MODEL}, Android ${Build.VERSION.RELEASE}\n"

    private fun unexpected(exit: ApplicationExitInfo): Boolean = when (exit.reason) {
        ApplicationExitInfo.REASON_CRASH, ApplicationExitInfo.REASON_CRASH_NATIVE, ApplicationExitInfo.REASON_ANR,
        ApplicationExitInfo.REASON_INITIALIZATION_FAILURE -> true
        // killed: only worth a word if the app was on screen (in the background Android may end it)
        ApplicationExitInfo.REASON_LOW_MEMORY, ApplicationExitInfo.REASON_SIGNALED,
        ApplicationExitInfo.REASON_EXCESSIVE_RESOURCE_USAGE ->
            exit.importance <= ActivityManager.RunningAppProcessInfo.IMPORTANCE_VISIBLE
        else -> false // left, stopped, updated, swiped away
    }

    private fun shortReason(reason: Int) = when (reason) {
        ApplicationExitInfo.REASON_ANR -> R.string.prime_crash_anr
        ApplicationExitInfo.REASON_LOW_MEMORY -> R.string.prime_crash_memory
        else -> R.string.prime_crash_crash
    }

    private fun reasonName(reason: Int) = when (reason) {
        ApplicationExitInfo.REASON_CRASH -> "crash (Java/Kotlin)"
        ApplicationExitInfo.REASON_CRASH_NATIVE -> "native crash"
        ApplicationExitInfo.REASON_ANR -> "not responding (ANR)"
        ApplicationExitInfo.REASON_INITIALIZATION_FAILURE -> "failed to start"
        ApplicationExitInfo.REASON_LOW_MEMORY -> "killed: low memory"
        ApplicationExitInfo.REASON_SIGNALED -> "killed by a signal"
        ApplicationExitInfo.REASON_EXCESSIVE_RESOURCE_USAGE -> "killed: excessive resource use"
        else -> "reason $reason"
    }
}
