// SPDX-License-Identifier: GPL-2.0-or-later

package org.dolphinemu.dolphinemu.ui.specimen

import kotlin.math.floor

/**
 * Prime Recomp: the creatures' sounds on a screen, as the game plays them with their clips (the clips' events, Creatures.h). Each
 * picture the scene says which clip each creature shows and how far in it is; this finds the events passed since the picture before.
 * A sound marked looped whose sample loops goes on while the creature shows that clip. Knows nothing of Android.
 */
class Hearing {
    /** A sound to start now; level 0..2 (1: as the game's levels give), pan -1 (left) to 1 (right) */
    class Cue(val creature: Creature, val sound: Int, val level: Float, val pan: Float)

    /** A sound that goes on while it is reported, picture after picture */
    class Hum(val creature: Creature, val sound: Int, val level: Float, val pan: Float)

    /** This picture's: filled by [hear], taken by the sound */
    val cues = ArrayList<Cue>()
    val hums = HashMap<Any, Hum>()

    private class Track(val clip: Creature.Clip, var time: Double)

    private val tracks = HashMap<Any, Track>()
    private val seen = HashSet<Any>()

    /** Before the scene's picture: a creature not heard in the last one is forgotten (its next clip starts afresh) */
    fun begin() {
        tracks.keys.retainAll(seen)
        seen.clear()
        cues.clear()
        hums.clear()
    }

    /**
     * One creature in this picture. who: the same object for it each picture (two of a kind are two); time: seconds into the clip,
     * past its end if it loops. A clip that starts with this picture sounds from its beginning; one already playing when first heard
     * (the screen opens on it) only from now. hums false: only its one-off sounds (a clip played for its sounds alone, next to the one
     * shown, which already hums).
     */
    fun hear(
        who: Any, creature: Creature, clipName: String, time: Double, loop: Boolean, level: Double, pan: Double, hums: Boolean = true
    ) {
        val clip = creature.clips[clipName] ?: return
        seen.add(who)
        val l = level.coerceIn(0.0, 2.0).toFloat()
        val p = pan.coerceIn(-1.0, 1.0).toFloat()
        if (hums)
            clip.events.firstOrNull { it.looped && creature.loops(it.sound) }?.let { this.hums[who] = Hum(creature, it.sound, l, p) }

        val t = tracks[who]
        val from = if (t != null && t.clip === clip && time >= t.time && time - t.time < JUMP) t.time
        else if (time < START) -1e-6 else time
        tracks[who] = Track(clip, time)
        if (l <= 0f || time <= from)
            return
        val length = clip.seconds.toDouble()
        val rounds = if (loop && length > 0) floor(from / length).toInt()..floor(time / length).toInt() else 0..0
        for (k in rounds) {
            for (e in clip.events) {
                if (e.looped && creature.loops(e.sound))
                    continue
                val at = e.time + k * length
                if (at > from && at <= time)
                    cues.add(Cue(creature, e.sound, l, p))
            }
        }
    }

    companion object {
        /** Seconds: a clip first heard this soon after its start sounds from the start */
        private const val START = .1

        /** Seconds: a step forward this long is a jump (no sounds for what was skipped) */
        private const val JUMP = 1.0
    }
}
