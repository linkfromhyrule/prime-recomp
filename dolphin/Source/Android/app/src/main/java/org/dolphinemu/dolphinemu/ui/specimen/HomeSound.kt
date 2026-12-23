// SPDX-License-Identifier: GPL-2.0-or-later

package org.dolphinemu.dolphinemu.ui.specimen

import android.content.Context
import android.media.AudioAttributes
import android.media.AudioFocusRequest
import android.media.AudioFormat
import android.media.AudioManager
import android.media.AudioTrack
import android.os.Handler
import android.os.Looper
import java.io.File
import java.io.IOException
import java.io.RandomAccessFile
import java.nio.ByteOrder
import java.nio.ShortBuffer
import java.nio.channels.FileChannel
import kotlin.concurrent.thread
import kotlin.math.max
import kotlin.math.min

/**
 * Prime Recomp: the start screen's music and the ambience under it, one pair per design, from the files that GamePreparation reads
 * from the player's disc (Sounds.h). Each plays from its start, then loops between the game's own loop points. Also the creatures'
 * own sounds ([hear]). Main thread, except the players' own writing threads.
 */
class HomeSound(context: Context, private val directory: () -> String?) {
    /** A sound file, mapped (the system reads it as it is played) */
    private class Clip(val rate: Int, val channels: Int, val loopStart: Int, val loopEnd: Int, val samples: ShortBuffer) {
        companion object {
            /** null: not there (yet), or not one of Sounds.h's files */
            fun read(file: File): Clip? = try {
                RandomAccessFile(file, "r").use { f ->
                    val map = f.channel.map(FileChannel.MapMode.READ_ONLY, 0, f.length()).order(ByteOrder.LITTLE_ENDIAN)
                    val tag = { at: Int -> String(ByteArray(4) { map.get(at + it) }, Charsets.US_ASCII) }
                    if (f.length() <= HEADER || tag(0) != "RIFF" || tag(104) != "phrs" || tag(120) != "data")
                        return null
                    val channels = map.getShort(22).toInt()
                    val rate = map.getInt(24)
                    val frames = (map.getInt(124).toLong() and 0xffffffffL) / (2 * max(channels, 1))
                    val loopStart = map.getInt(88)
                    val loopEnd = map.getInt(92)
                    if (channels !in 1..2 || rate !in 8000..48000 || frames <= 0 || HEADER + frames * 2 * channels > f.length() ||
                        loopStart < 0 || loopEnd < loopStart || loopEnd >= frames)
                        return null
                    map.position(HEADER.toInt())
                    Clip(rate, channels, loopStart, loopEnd, map.slice().order(ByteOrder.LITTLE_ENDIAN).asShortBuffer())
                }
            } catch (_: IOException) {
                null
            }
        }
    }

    /** One clip playing; [gain] goes towards [wanted] (0..1) by [update] */
    private class Player(clip: Clip, private val level: Float) {
        @Volatile
        private var running = true

        /** Paused: the writing thread waits on [lock] (a paused track's write returns at once: it would spin) */
        private var held = false
        private val lock = Object()
        var gain = 0f
        var wanted = 1f

        /** Gone once it is silent */
        var ending = false

        /** false once the writing thread has ended: stopped, or the system took the track away (audio output changed) */
        val alive get() = running

        private val track = AudioTrack.Builder()
            .setAudioAttributes(ATTRIBUTES)
            .setAudioFormat(
                AudioFormat.Builder().setEncoding(AudioFormat.ENCODING_PCM_16BIT).setSampleRate(clip.rate)
                    .setChannelMask(if (clip.channels == 2) AudioFormat.CHANNEL_OUT_STEREO else AudioFormat.CHANNEL_OUT_MONO).build()
            )
            .setTransferMode(AudioTrack.MODE_STREAM)
            .setBufferSizeInBytes(
                max(
                    AudioTrack.getMinBufferSize(
                        clip.rate, if (clip.channels == 2) AudioFormat.CHANNEL_OUT_STEREO else AudioFormat.CHANNEL_OUT_MONO,
                        AudioFormat.ENCODING_PCM_16BIT
                    ),
                    clip.rate * clip.channels * 2 / 4 // a quarter of a second
                )
            )
            .build()

        init {
            try {
                track.setVolume(0f)
                track.play()
                start(clip)
            } catch (e: Exception) {
                running = false
                track.release() // (the caller does without this part)
                throw e
            }
        }

        private fun start(clip: Clip) {
            val samples = clip.samples.duplicate()
            thread(name = "PrimeHomeSound") {
                val ch = clip.channels
                val chunk = ShortArray(4096 / ch * ch)
                var frame = 0
                try {
                    while (running) {
                        synchronized(lock) {
                            while (held && running)
                                lock.wait()
                        }
                        var n = 0
                        while (n < chunk.size) {
                            val take = min((clip.loopEnd + 1 - frame) * ch, chunk.size - n)
                            samples.position(frame * ch)
                            samples.get(chunk, n, take)
                            n += take
                            frame += take / ch
                            if (frame > clip.loopEnd)
                                frame = clip.loopStart
                        }
                        // (blocks while the track plays and its buffer is full; stop() ends it)
                        var at = 0
                        while (at < n && running) {
                            val written = track.write(chunk, at, n - at, AudioTrack.WRITE_BLOCKING)
                            if (written < 0)
                                return@thread
                            if (written == 0) { // (paused meanwhile: wait before writing on; else no room yet, a moment)
                                synchronized(lock) {
                                    while (held && running)
                                        lock.wait()
                                }
                                Thread.sleep(10)
                            }
                            at += written
                        }
                    }
                } catch (_: InterruptedException) {
                } finally {
                    running = false
                    track.release()
                }
            }
        }

        /** dt: seconds since the last call */
        fun update(dt: Float) {
            val step = dt / FADE_SECONDS
            gain = if (gain < wanted) min(wanted, gain + step) else max(wanted, gain - step)
            whileRunning { track.setVolume(gain * level) }
        }

        fun pause() {
            synchronized(lock) { held = true }
            whileRunning { track.pause() }
        }

        fun resume() {
            whileRunning { track.play() }
            synchronized(lock) {
                held = false
                lock.notifyAll()
            }
        }

        fun stop() = whileRunning {
            running = false
            synchronized(lock) { lock.notifyAll() }
            track.stop() // (a write waiting for room returns)
        }

        /** (the writing thread releases the track when it ends, also after an error) */
        private fun whileRunning(action: () -> Unit) {
            if (!running)
                return
            try {
                action()
            } catch (_: IllegalStateException) {
            }
        }
    }

    private val audio = context.getSystemService(AudioManager::class.java)

    /** Other sound (a call, another app's music) has the say: ours fades out until it gives it back */
    private var focusLost = false
    private var focusHeld = false
    private val focus = AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN).setAudioAttributes(ATTRIBUTES)
        .setOnAudioFocusChangeListener({ change ->
            focusLost = change != AudioManager.AUDIOFOCUS_GAIN
            if (change == AudioManager.AUDIOFOCUS_LOSS)
                focusHeld = false // (asked for again on the next resume)
            aim()
        }, Handler(Looper.getMainLooper()))
        .build()

    /** Seconds until a track the system took away is made again */
    private var retryIn = 0f

    private var design: HomeDesign? = null
    private val players = ArrayList<Player>()

    /** The creatures' sounds; made when there is one to play */
    private var voices: CreatureVoices? = null

    /** Seconds until a voices track the system took away is made again (apart from the music's [retryIn]) */
    private var voicesRetryIn = 0f
    private val current = ArrayList<Player>()
    private var quiet = false
    private var paused = false

    /** After [release]: plays nothing more (a picture still loading may ask for its design's sound after the screen closed) */
    private var released = false

    /** Turned off in the settings */
    var enabled = true
        set(on) {
            field = on
            val d = design
            design = null
            play(d)
        }

    /** The sound of a design, faded over from the one before; null: none */
    fun play(d: HomeDesign?) {
        if (released || d == design && (d == null || current.isNotEmpty()))
            return
        for (p in current) {
            p.wanted = 0f
            p.ending = true
        }
        current.clear()
        design = d
        if (d == null || !enabled) {
            releaseFocus()
            return
        }
        val dir = directory() ?: return releaseFocus()
        for ((part, level) in listOf("music" to MUSIC, "ambience" to AMBIENCE)) {
            val clip = Clip.read(File(dir, "${d.sound}_$part.wav")) ?: continue
            val p = try {
                Player(clip, level * d.loudness)
            } catch (_: Exception) {
                continue // (no audio output, or too many tracks: the screen does without)
            }
            if (paused)
                p.pause()
            players.add(p)
            current.add(p)
        }
        if (current.isEmpty())
            releaseFocus() // (no files yet: other apps' sound plays on)
        else if (!paused)
            holdFocus()
        aim()
    }

    private fun aim() {
        for (p in current)
            p.wanted = if (quiet || focusLost) 0f else 1f
    }

    private fun holdFocus() {
        if (focusHeld)
            return
        focusHeld = true
        focusLost = audio.requestAudioFocus(focus) != AudioManager.AUDIOFOCUS_REQUEST_GRANTED
    }

    private fun releaseFocus() {
        if (!focusHeld)
            return
        focusHeld = false
        audio.abandonAudioFocusRequest(focus)
    }

    /** The files may be there now: plays the design's sound if it had none */
    fun filesMade() {
        val d = design
        if (d != null && current.isEmpty()) {
            design = null
            play(d)
        }
    }

    /** Fades out (Play: the game takes over), and back in */
    fun setQuiet(on: Boolean) {
        if (on == quiet)
            return
        quiet = on
        aim()
    }

    /** Each picture of the screen; dt in seconds */
    fun update(dt: Float) {
        val it = players.iterator()
        while (it.hasNext()) {
            val p = it.next()
            p.update(dt)
            if (p.ending && p.gain <= 0f || !p.alive) {
                p.stop()
                it.remove()
            }
        }
        // a track the system took away (headphones in or out, the audio service restarted): the design's sound again, now and then
        retryIn = max(0f, retryIn - dt)
        voicesRetryIn = max(0f, voicesRetryIn - dt)
        if (current.any { !it.alive } && !paused && retryIn <= 0f) {
            retryIn = RETRY_SECONDS
            current.removeAll { !it.alive }
            val d = design
            design = null
            play(d)
        }
    }

    /** The creatures' sounds of this picture (after the scene's frame) */
    fun hear(h: Hearing) {
        if (released || paused)
            return
        val on = enabled && !focusLost
        if (voices?.alive == false) { // (the system took the track away: another, in a while)
            voices = null
            voicesRetryIn = RETRY_SECONDS
        }
        var v = voices
        if (v == null) {
            if (!on || h.cues.isEmpty() && h.hums.isEmpty() || voicesRetryIn > 0f)
                return
            v = try {
                CreatureVoices(ATTRIBUTES)
            } catch (_: Exception) {
                voicesRetryIn = RETRY_SECONDS
                return // (no audio output, or too many tracks: the screen does without)
            }
            voices = v
        }
        v.hear(h, if (on) 1f else 0f)
    }

    fun pause() {
        paused = true
        for (p in players)
            p.pause()
        voices?.pause()
        releaseFocus()
    }

    fun resume() {
        paused = false
        for (p in players)
            p.resume()
        if (current.isNotEmpty())
            holdFocus()
        aim()
    }

    fun release() {
        released = true
        voices?.stop()
        voices = null
        for (p in players)
            p.stop()
        players.clear()
        current.clear()
        design = null
        releaseFocus()
    }

    companion object {
        private const val HEADER = 128L
        private const val FADE_SECONDS = 1.5f
        private const val RETRY_SECONDS = 5f

        private val ATTRIBUTES = AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_GAME)
            .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC).build()

        /** How loud each part plays (of the system's volume) */
        private const val MUSIC = .3f
        private const val AMBIENCE = .18f
    }
}
