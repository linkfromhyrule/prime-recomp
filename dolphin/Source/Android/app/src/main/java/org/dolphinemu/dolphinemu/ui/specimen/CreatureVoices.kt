// SPDX-License-Identifier: GPL-2.0-or-later

package org.dolphinemu.dolphinemu.ui.specimen

import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioTrack
import kotlin.concurrent.thread
import kotlin.math.PI
import kotlin.math.cos
import kotlin.math.max
import kotlin.math.min
import kotlin.math.pow
import kotlin.math.sin
import kotlin.random.Random

/**
 * Prime Recomp: plays the creatures' sounds of the start screen ([Hearing]) through one track of its own: each sample at its pitch,
 * level and place from left to right, mixed. Main thread, except the track's writing thread.
 */
class CreatureVoices(attributes: AudioAttributes) {
    /** volume: the variant's own (the game's macro) */
    private class Voice(val sample: Creature.Sample, val volume: Float, val step: Double, var wait: Int, val looped: Boolean) {
        var at = 0.0
        var left = 0f
        var right = 0f
        var wantLeft = 0f
        var wantRight = 0f
        var ending = false
        var done = false

        fun aim(level: Float, pan: Float) {
            val a = (pan + 1) * PI / 4 // equal loudness across
            wantLeft = level * volume * EFFECTS * cos(a).toFloat() * SQRT2
            wantRight = level * volume * EFFECTS * sin(a).toFloat() * SQRT2
        }
    }

    @Volatile
    private var running = true
    private val lock = Object()

    /** All playing; changed under [lock] */
    private val voices = ArrayList<Voice>()
    private val hums = HashMap<Any, Pair<Hearing.Hum, Voice>>()

    /** false once the writing thread has ended (stopped, or the system took the track away) */
    val alive get() = running

    private val track = AudioTrack.Builder()
        .setAudioAttributes(attributes)
        .setAudioFormat(
            AudioFormat.Builder().setEncoding(AudioFormat.ENCODING_PCM_16BIT).setSampleRate(RATE)
                .setChannelMask(AudioFormat.CHANNEL_OUT_STEREO).build()
        )
        .setTransferMode(AudioTrack.MODE_STREAM)
        .setBufferSizeInBytes(
            max(
                AudioTrack.getMinBufferSize(RATE, AudioFormat.CHANNEL_OUT_STEREO, AudioFormat.ENCODING_PCM_16BIT),
                RATE * 4 / 20 // a 20th of a second
            )
        )
        .build()

    init {
        try {
            track.play()
            start()
        } catch (e: Exception) {
            running = false
            track.release()
            throw e
        }
    }

    private fun start() = thread(name = "PrimeCreatureVoices") {
        val mix = FloatArray(CHUNK * 2)
        val out = ShortArray(CHUNK * 2)
        try {
            while (running) {
                synchronized(lock) {
                    // nothing to play: the track rests until something comes ([hear] wakes this)
                    if (voices.isEmpty() && running) {
                        try {
                            track.pause()
                        } catch (_: IllegalStateException) {
                        }
                        while (voices.isEmpty() && running)
                            lock.wait()
                        try {
                            track.play()
                        } catch (_: IllegalStateException) {
                        }
                    }
                    mix.fill(0f)
                    for (v in voices)
                        play(v, mix)
                    voices.removeAll { it.done }
                }
                for (i in out.indices)
                    out[i] = (mix[i] * 32767).coerceIn(-32768f, 32767f).toInt().toShort()
                var at = 0
                while (at < out.size && running) {
                    val written = track.write(out, at, out.size - at, AudioTrack.WRITE_BLOCKING)
                    if (written < 0)
                        return@thread
                    if (written == 0)
                        Thread.sleep(5) // (no room yet)
                    at += written
                }
            }
        } catch (_: InterruptedException) {
        } finally {
            running = false
            track.release()
        }
    }

    /** One chunk of a voice, added to mix; levels glide over the chunk (no clicks) */
    private fun play(v: Voice, mix: FloatArray) {
        val pcm = v.sample.pcm
        val loopEnd = v.sample.loopStart + v.sample.loopLength
        if (v.ending) {
            v.wantLeft = 0f
            v.wantRight = 0f
        }
        val dl = (v.wantLeft - v.left) / CHUNK
        val dr = (v.wantRight - v.right) / CHUNK
        for (i in 0 until CHUNK) {
            v.left += dl
            v.right += dr
            if (v.wait > 0) {
                v.wait--
                continue
            }
            if (v.looped) {
                while (v.at >= loopEnd)
                    v.at -= v.sample.loopLength
            }
            val n = v.at.toInt()
            if (!v.looped && n >= pcm.size - 1) {
                v.done = true
                return
            }
            val next = if (v.looped && n + 1 >= loopEnd) v.sample.loopStart else min(n + 1, pcm.size - 1)
            val f = (v.at - n).toFloat()
            val s = (pcm[n] + (pcm[next] - pcm[n]) * f) / 32768f
            mix[i * 2] += s * v.left
            mix[i * 2 + 1] += s * v.right
            v.at += v.step
        }
        // exactly where wanted (the steps' rounding would leave a fading voice just above 0, never done)
        v.left = v.wantLeft
        v.right = v.wantRight
        if (v.ending)
            v.done = true
    }

    /** looped: a hum ([Creature.loops]: every variant's sample loops) */
    private fun voice(creature: Creature, sound: Int, looped: Boolean): Voice {
        val variants = creature.sounds[sound].variants
        var pick = Random.nextFloat() * variants.sumOf { it.weight.toDouble() }.toFloat()
        val v = variants.firstOrNull { pick -= it.weight; pick < 0 } ?: variants.last()
        val sample = creature.samples[v.sample]
        val note = (v.low.toInt()..v.high.toInt()).random()
        val step = sample.rate * 2.0.pow(note / 12.0) / RATE
        return Voice(sample, v.volume.coerceIn(0f, 1f), step, (v.delay * RATE).toInt(), looped && sample.loopLength > 0)
    }

    /** This picture's sounds; volume: 0 (silent: off, or other sound has the say) to 1 */
    fun hear(h: Hearing, volume: Float) {
        synchronized(lock) {
            // silent (sound off, a call): what was started fades out too
            if (volume <= 0) {
                for (v in voices)
                    v.ending = true
            }
            if (volume > 0) {
                for (c in h.cues) {
                    val v = voice(c.creature, c.sound, false)
                    v.aim(c.level * volume, c.pan)
                    // starts at its level: the sound's own attack
                    v.left = v.wantLeft
                    v.right = v.wantRight
                    voices.add(v)
                }
                // too many at once: the oldest go
                while (voices.count { !it.looped && !it.done } > MAX_VOICES)
                    voices.first { !it.looped && !it.done }.done = true
            }
            // the hums still wanted carry on; a new sound for the same creature fades over
            val it = hums.entries.iterator()
            while (it.hasNext()) {
                val (key, pair) = it.next()
                val want = h.hums[key]
                if (volume <= 0 || want == null || want.creature !== pair.first.creature || want.sound != pair.first.sound) {
                    pair.second.ending = true
                    it.remove()
                }
            }
            if (volume > 0) {
                for ((key, hum) in h.hums) {
                    val v = hums[key]?.second ?: voice(hum.creature, hum.sound, true).also {
                        voices.add(it)
                        hums[key] = hum to it
                    }
                    v.aim(hum.level * volume, hum.pan)
                }
            }
            if (voices.isNotEmpty())
                lock.notifyAll()
        }
    }

    /** Hums out at once; what was started plays to its end (the cry as the game takes over), then the track rests */
    fun pause() {
        synchronized(lock) {
            for ((_, pair) in hums)
                pair.second.ending = true
            hums.clear()
        }
    }

    fun stop() {
        running = false
        synchronized(lock) { lock.notifyAll() }
        try {
            track.stop()
        } catch (_: IllegalStateException) {
        }
    }

    companion object {
        private const val RATE = 48000
        private const val CHUNK = 256
        private const val MAX_VOICES = 16
        private const val SQRT2 = 1.4142135f

        /** How loud a sound at full level plays (of the system's volume), by ear next to the music (HomeSound) */
        private const val EFFECTS = .45f
    }
}
