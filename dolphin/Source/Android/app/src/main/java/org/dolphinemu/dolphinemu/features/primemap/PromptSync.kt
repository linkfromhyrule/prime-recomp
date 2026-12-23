// SPDX-License-Identifier: GPL-2.0-or-later
//
// Mapping-aware button prompts. PromptMaker draws Thor-style prompts into Load/Textures/R3M/0 - PrimeHackDS Button
// Prompts (named to sort first: Dolphin uses the first file it finds for a texture), showing the gamepad button
// that each Wii button is mapped to in Wii Remote 1's mapping (Config/WiimoteNew.ini). Sources are the player's own
// HD interface and controller icon packs (see PromptMaker). It runs when the emulation screen resumes (game start,
// back from the settings) and after the controller settings are saved, on a background thread. A stamp file
// (version + labels + source fingerprint) skips the drawing when nothing changed. Only files whose bytes differ are
// rewritten; Dolphin's texture folder watcher reloads them while the game runs. No per-frame work.
package org.dolphinemu.dolphinemu.features.primemap

import android.os.SystemClock
import android.util.Log
import org.dolphinemu.dolphinemu.utils.DirectoryInitialization
import java.io.File
import java.util.concurrent.Executors

object PromptSync {
    const val TAG = "PromptSync"
    private const val R3M = "Load/Textures/R3M"
    const val PROMPTS = "0 - PrimeHackDS Button Prompts"
    private const val STAMP = "prompts.stamp"
    private const val SECTION = "Wiimote1"

    /** Prompt group (PromptMaker) -> its key in WiimoteNew.ini. */
    private val GROUPS = mapOf(
        "A" to "Buttons/A", "B" to "Buttons/B", "ONE" to "Buttons/1", "TWO" to "Buttons/2",
        "MINUS" to "Buttons/-", "PLUS" to "Buttons/+", "DDOWN" to "D-Pad/Down",
        "C" to "Nunchuk/Buttons/C", "Z" to "Nunchuk/Buttons/Z")

    /** Android input name (as Dolphin writes it) -> prompt label. Analog triggers: AXIS_LTRIGGER (17) and AXIS_BRAKE
     *  (23) are L2, AXIS_RTRIGGER (18) and AXIS_GAS (22) are R2; the hat (15 = x, 16 = y) is the D-pad. */
    private val INPUTS = mapOf(
        "Button A" to "A", "Button B" to "B", "Button X" to "X", "Button Y" to "Y",
        "Button L1" to "L1", "Button R1" to "R1", "Button L2" to "L2", "Button R2" to "R2",
        "Button L3" to "L3", "Button R3" to "R3",
        "Start" to "START", "Select" to "SELECT", "Button Start" to "START", "Button Select" to "SELECT",
        "Up" to "UP", "Down" to "DOWN", "Left" to "LEFT", "Right" to "RIGHT",
        "Axis 17+" to "L2", "Axis 23+" to "L2", "Axis 18+" to "R2", "Axis 22+" to "R2",
        "Axis 16-" to "UP", "Axis 16+" to "DOWN", "Axis 15-" to "LEFT", "Axis 15+" to "RIGHT")

    private val QUOTED = Regex("`([^`]*)`")
    private val PLAIN = Regex("[A-Za-z0-9_ ]+")
    private val executor = Executors.newSingleThreadExecutor()
    private var lastLabels: Map<String, String>? = null // executor thread only

    /** Brings the prompts in line with the current mapping, off the calling thread. */
    @JvmStatic
    fun sync() {
        if (!DirectoryInitialization.areDolphinDirectoriesReady()) return
        val user = File(DirectoryInitialization.getUserDirectory())
        executor.execute {
            try {
                syncNow(user)
            } catch (e: Exception) {
                Log.w(TAG, "prompt sync failed", e)
            }
        }
    }

    /** The packs changed (TextureImport): looks at them again although the mapping is the same. */
    fun packsChanged() {
        executor.execute { lastLabels = null }
        sync()
    }

    /** Waits (up to `ms`) for a sync already queued, so a game that boots right after its first draw finds the files:
     *  Dolphin lists the texture folders at boot and only reloads files changed later, not new ones. */
    @JvmStatic
    fun await(ms: Long) {
        try {
            executor.submit {}.get(ms, java.util.concurrent.TimeUnit.MILLISECONDS)
        } catch (e: Exception) {
            Log.w(TAG, "prompt sync still running at boot", e)
        }
    }

    /** Thor label for a mapping expression: the first known input of a plain OR of inputs, else null (unmapped, or a
     *  combination such as `L1` & `Up` or `A` + `B`, which keeps its current prompt). */
    fun labelFor(expr: String): String? {
        val names = QUOTED.findAll(expr).map { it.groupValues[1] }.toMutableList()
        for (piece in expr.replace(QUOTED, "").split('|')) {
            val p = piece.trim()
            if (p.isEmpty()) continue
            if (!PLAIN.matches(p)) return null // an operator or function call: not a plain OR
            names += p
        }
        return names.firstNotNullOfOrNull { INPUTS[it.substringAfterLast(':')] }
    }

    /** Redraws the prompts when the mapping, the source packs or the drawing changed. The first sync after an app
     *  start and after packsChanged checks the stamp (one walk over the packs); others return early while the mapping is unchanged. */
    private fun syncNow(user: File) {
        val r3m = File(user, R3M)
        if (!r3m.isDirectory) return
        val mapping = readSection(File(user, "Config/WiimoteNew.ini"), SECTION)
        val labels = GROUPS.mapValues { (group, key) -> labelFor(mapping[key] ?: "") ?: PromptMaker.DEFAULTS.getValue(group) }
        if (labels == lastLabels) return // same mapping as the last sync in this process
        val t0 = SystemClock.elapsedRealtime()
        val out = File(r3m, PROMPTS)
        val src = PromptMaker.findSources(r3m, out)
        if (!src.usable) return // packs not installed (yet): the game keeps its Wii prompts; checked again next sync
        val stamp = "v${PromptMaker.VERSION} ${labels.toSortedMap()} ${src.fingerprint()}"
        val stampFile = File(out, STAMP)
        if (stampFile.isFile && stampFile.readText() == stamp) { lastLabels = labels; return }
        val made = PromptMaker.make(src, labels, out)
        if (made.failed == 0) { // a prompt that failed to draw is tried again on the next sync
            stampFile.writeText(stamp)
            lastLabels = labels
        }
        Log.i(TAG, "prompts ${labels.entries.joinToString { "${it.key}=${it.value}" }}: ${made.written} files written, " +
            "${made.failed} failed, in ${SystemClock.elapsedRealtime() - t0} ms")
    }

    /** `key = value` lines of one INI section. */
    private fun readSection(file: File, section: String): Map<String, String> {
        if (!file.isFile) return emptyMap()
        val out = HashMap<String, String>()
        var inside = false
        file.forEachLine { raw ->
            val line = raw.trim()
            if (line.startsWith("[")) {
                inside = line == "[$section]"
            } else if (inside) {
                val eq = line.indexOf('=')
                if (eq > 0) out[line.substring(0, eq).trim()] = line.substring(eq + 1).trim()
            }
        }
        return out
    }
}
