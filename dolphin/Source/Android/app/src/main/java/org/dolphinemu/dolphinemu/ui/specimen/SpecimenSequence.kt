// SPDX-License-Identifier: GPL-2.0-or-later

package org.dolphinemu.dolphinemu.ui.specimen

import kotlin.math.PI
import kotlin.math.cos
import kotlin.math.exp
import kotlin.math.max
import kotlin.math.min
import kotlin.math.pow
import kotlin.math.sin
import kotlin.math.sqrt

/**
 * Prime Recomp: what is where on the Specimen screen at each moment: the door, the ring of lights, the Metroid and how visible each
 * part of the interface is. Made and checked as design/enemy/moving.html, whose numbers these are. Knows nothing of Android.
 */
class SpecimenSequence : HomeScene {
    enum class State {
        /** Nothing is known yet: the dark room */
        WAIT,
        /** No disc chosen */
        DISC,
        /** The disc is being looked at: a light runs round the ring */
        READING,
        /** The games are being prepared: the door opens with [progress], the Metroid is behind it */
        PREPARING,
        /** They are ready: the Metroid comes in */
        ENTER,
        HOME,
        /** The app starts and all is ready: a shorter entrance */
        LATER,
        /** The Metroid lunges at the player, black */
        PLAY
    }

    /** One picture */
    class Frame(
        val door: Float, val ring: Float, val dim: Float, val flash: Float, val chase: Float, val clock: Float,
        val x: Float, val y: Float, val z: Float,
        /** 0: no Metroid */
        val visible: Float,
        /** 5 matrices; null: no Metroid */
        val bones: FloatArray?,
        override val black: Float, override val zoom: Float
    ) : SceneFrame() {
        override val pivotX get() = .643f
        override val pivotY get() = .485f
    }

    override val hearing = Hearing()

    /** Without one the room stays empty */
    var creature: Creature? = null
        set(value) {
            field = value?.takeIf { it.rest.size == BONES && CLIPS.all(it.clips::containsKey) }
        }

    /** Android's "remove animations": nothing moves by itself, and the entrances are left out */
    override var still = false

    /** 0 to 1, how far the preparation is; the door follows smoothly */
    var progress = 0.0

    /** What the ring and the door show of it */
    var shown = 0.0
        private set

    override var state = State.WAIT
        private set

    /** Seconds in this state */
    override var time = 0.0
        private set

    private var clock = 0.0
    private var readingEnd = Double.MAX_VALUE
    private var afterReading = State.PREPARING
    private var skipped = false

    private class Pose {
        var door = 0.0
        var ring = 0.0
        var dim = 1.0
        var flash = 0.0
        var chase = 0.0
        var place = HOME_PLACE
        var yaw = 0.0
        var pitch = 0.0
        var here = true
        var arriving = 1.0
        var black = 0.0
        var zoom = 1.0
        var shake = 0.0
        var bob = .16

        fun numbers() = doubleArrayOf(place[0], place[1], place[2], yaw, pitch, door)
    }

    // A change of state keeps place and speed: the difference and its speed fade out like a damped spring
    private var difference = DoubleArray(6)
    private var speed = DoubleArray(6)
    private var since = 0.0

    // The clip being played, and the one it fades from
    private var clip = "ready"
    private var clipTime = 0.0
    private var from: String? = null
    private var fromTime = 0.0
    private var snapshot: DoubleArray? = null
    private var fade = 1.0
    private var fadeSeconds = .35

    /** Changes to a state; [READING][State.READING] is left with [endReading] */
    override fun go(wanted: State, keep: Boolean) {
        val next = if (still && (wanted == State.ENTER || wanted == State.LATER)) State.HOME else wanted
        val before = carried()
        val beforeSpeed = speedOf(before.numbers(), -STEP, ::carried)
        state = next
        time = if (still) LONG else 0.0
        skipped = false
        when (next) {
            State.WAIT, State.DISC, State.READING -> shown = 0.0
            State.ENTER, State.HOME, State.LATER -> shown = 1.0
            else -> {}
        }
        readingEnd = Double.MAX_VALUE
        val after = pose()
        val afterSpeed = speedOf(after.numbers(), STEP, ::pose)
        val moves = keep && before.here && after.here && next != State.LATER && !still
        val doorMoves = next != State.LATER && next != State.DISC && next != State.WAIT && !still
        val a = before.numbers()
        val b = after.numbers()
        difference = DoubleArray(6) { if (if (it < 5) moves else doorMoves) a[it] - b[it] else 0.0 }
        speed = DoubleArray(6) { if (moves) beforeSpeed[it] - afterSpeed[it] else 0.0 }
        since = 0.0
        play(
            when (next) {
                State.PLAY -> "intorev"
                State.LATER -> "float"
                else -> "ready"
            }, if (next == State.PLAY) .12 else .4
        )
    }

    /** The disc is known: the light in the ring goes out, then comes `next` */
    fun endReading(next: State) {
        if (state != State.READING || still) {
            go(next)
        } else {
            if (readingEnd == Double.MAX_VALUE)
                readingEnd = max(time, 1.6)
            afterReading = next // (the last word counts: the work can fail while the light is still going out)
        }
    }

    /** A button or a tap during an entrance; true: it was one */
    override fun skip(): Boolean {
        if (state != State.ENTER && state != State.LATER)
            return false
        go(State.HOME)
        skipped = true
        return true
    }

    override fun advance(dt: Double) {
        if (still) {
            shown = if (state == State.PREPARING) progress else shown
            if (state == State.PREPARING && progress >= 1)
                go(State.HOME)
            return
        }
        clock += dt
        time += dt
        clipTime += dt
        fromTime += dt
        fade = min(1.0, fade + dt / fadeSeconds)
        since += dt
        when (state) {
            State.READING -> if (time > readingEnd + .4) go(afterReading)
            State.PREPARING -> {
                // the work is counted in pieces; the door should not jump
                shown += (progress - shown) * (1 - exp(-dt * 1.2))
                if (progress >= 1 && shown > .995)
                    go(State.ENTER)
            }

            State.ENTER -> {
                if (time > .75 && time < 2 && clip == "ready") play("float", .6)
                if (time > 2.3 && clip == "float") play("ready", 1.2)
                if (time > 4.4) go(State.HOME)
            }

            State.LATER -> {
                if (time > 1.2 && clip == "float") play("ready", 1.1)
                if (time > 2.6) go(State.HOME)
            }

            State.PLAY -> {
                if (time > .25 && clip == "intorev") play("rev", .06)
                if (time > .80 && clip == "rev") play("attack", .2)
            }

            else -> {}
        }
    }

    /** Play is over: the screen is black */
    override val playDone get() = state == State.PLAY && time > 1.42

    override fun frame(): Frame {
        val o = carried()
        val place = o.place.copyOf()
        if (o.shake != 0.0) {
            place[0] += o.shake * sin(clock * 71)
            place[1] += o.shake * sin(clock * 89 + 1)
        }
        val creature = creature
        val visible = if (o.here && creature != null) o.arriving else 0.0
        // behind the door: quieter
        if (visible > 0 && creature != null) {
            hearing.hear(this, creature, clip, clipTime, clip != "intorev", visible * mix(.45, 1.0, smooth(-1.8, .3, place[2])), place[0] * .5)
            // Play: the screech of the game's attack (its clip for the sounds alone: the swoosh, the cry at .38 s into it)
            if (state == State.PLAY && time >= CRY_AT)
                hearing.hear(CRY, creature, "cry", time - CRY_AT, false, visible, place[0] * .5, hums = false)
        }
        return Frame(
            o.door.toFloat(), o.ring.toFloat(), o.dim.toFloat(), o.flash.toFloat(), o.chase.toFloat(), clock.toFloat(),
            place[0].toFloat(), place[1].toFloat(), place[2].toFloat(), visible.toFloat(),
            if (visible > 0 && creature != null) bones(creature, o, place) else null,
            o.black.toFloat(), o.zoom.toFloat()
        )
    }

    // ---- how visible the parts of the interface are

    override val discAlpha
        get() = when (state) {
            State.DISC -> smooth(0.0, .5, time)
            State.READING -> 1 - smooth(0.0, .25, time)
            else -> 0.0
        }
    override val readingAlpha
        get() = if (state == State.READING) smooth(.25, .6, time) * (1 - smooth(readingEnd, readingEnd + .35, time)) else 0.0
    override val preparingAlpha
        get() = when (state) {
            State.PREPARING -> smooth(0.0, .4, time)
            State.ENTER -> 1 - smooth(.5, .95, time)
            else -> 0.0
        }
    override val homeAlpha
        get() = when (state) {
            State.HOME -> if (skipped) smooth(0.0, .3, time) else 1.0
            State.ENTER -> smooth(2.5, 3.3, time)
            State.LATER -> smooth(1.0, 1.6, time)
            State.PLAY -> 1 - smooth(.05, .4, time)
            else -> 0.0
        }
    override val barsAlpha
        get() = when (state) {
            State.WAIT -> 0.0
            State.PLAY -> 1 - smooth(.05, .4, time)
            State.LATER -> smooth(1.0, 1.6, time)
            else -> 1.0
        }
    override val veilAlpha get() = if (state == State.PLAY) 1 - smooth(.1, .8, time) else 1.0

    // ---- the poses

    private fun pose(): Pose {
        val t = time
        val c = clock
        val o = Pose()
        o.ring = shown
        o.yaw = 2.9 + .10 * sin(c * .53)
        o.pitch = .15 + .05 * sin(c * .7 + 1)
        when (state) {
            State.WAIT, State.DISC -> {
                o.dim = .42
                o.here = false
            }

            State.READING -> {
                o.dim = mix(.42, 1.0, smooth(.1, 1.5, t))
                o.chase = if (still) 0.0 else smooth(0.0, .3, t) * (1 - smooth(readingEnd, readingEnd + .4, t))
                o.here = false
            }

            State.PREPARING -> {
                o.door = .6 * max(shown, 0.0).pow(.6)
                val w = c * .32
                val near = smooth(.45, .95, sin(w * 1.7))
                o.place = doubleArrayOf(
                    .34 + .26 * sin(w * 2.1) * (1 - near) - .12 * near, .07 * sin(w * 3.1) + .03, -1.75 + .75 * near
                )
                o.yaw = 2.9 + .45 * sin(w * 1.4) * (1 - near)
                o.arriving = smooth(0.0, 2.0, t)
            }

            State.ENTER -> {
                val u = clamp((t - .7) / 2.75)
                o.door = mix(.6, .92, softer((t - .3) / 1.05))
                o.door = mix(o.door, .84, smooth(3.0, 4.2, t))
                o.flash = exp(-((t - .28) / .16).pow(2))
                o.place = path(mix(smooth(0.0, 1.0, u), softer(u), .5))
                o.pitch += -.30 * softer(u / .42) * (1 - softer((u - .45) / .55))
                o.yaw += -.25 * (1 - softer(u)) + .16 * sin(PI * softer(u))
            }

            State.HOME -> o.door = .84
            State.LATER -> {
                o.ring = smooth(0.0, .55, t)
                val u = clamp((t - .4) / 1.7)
                o.door = mix(0.0, .92, softer((t - .15) / .85))
                o.door = mix(o.door, .84, smooth(1.5, 2.3, t))
                o.dim = mix(.5, 1.0, smooth(0.0, .4, t))
                o.place = path(smooth(0.0, 1.0, u))
                o.pitch += -.26 * softer(u / .42) * (1 - softer((u - .45) / .55))
                o.yaw += -.3 * (1 - softer(u))
            }

            State.PLAY -> {
                val b = smooth(0.0, .6, t)
                val l = clamp((t - .82) / .46)
                val e = l * l * (1.4 * l - .4)
                o.door = .84
                o.place = mix(mix(HOME_PLACE, doubleArrayOf(-.05, .12, .75), b), doubleArrayOf(-1.36, -.30, 4.75), e)
                o.shake = .018 * smooth(.2, .7, t) * (1 - smooth(.82, .95, t))
                o.yaw = mix(2.9, PI - .22, b)
                o.pitch = mix(.15, .0, b)
                o.zoom = 1 + .05 * smooth(.75, 1.3, t)
                o.black = smooth(1.25, 1.36, t)
                o.bob = mix(.16, 0.0, b)
                o.flash = .35 * smooth(.1, .8, t)
            }
        }
        return o
    }

    private fun carried(): Pose {
        val o = pose()
        val fading = exp(-SPRING * since)
        val c = o.numbers()
        for (i in c.indices)
            c[i] += (difference[i] + (speed[i] + SPRING * difference[i]) * since) * fading
        o.place = doubleArrayOf(c[0], c[1], c[2])
        o.yaw = c[3]
        o.pitch = c[4]
        o.door = min(.92, max(0.0, c[5]))
        return o
    }

    /** How fast the numbers of `what` change now, seen from `step` seconds away */
    private fun speedOf(now: DoubleArray, step: Double, what: () -> Pose): DoubleArray {
        time += step
        clock += step
        since += step
        val there = what().numbers()
        time -= step
        clock -= step
        since -= step
        return DoubleArray(6) { (there[it] - now[it]) / step }
    }

    // ---- the Metroid's skeleton

    private fun play(name: String, seconds: Double) {
        if (clip == name)
            return
        val creature = creature
        snapshot = if (fade < 1 && from != null && creature != null) blend(creature) else null
        from = clip
        fromTime = clipTime
        clip = name
        clipTime = 0.0
        fade = 0.0
        fadeSeconds = seconds
    }

    private fun sample(creature: Creature, name: String, t: Double): DoubleArray {
        val c = creature.clips.getValue(name)
        val last = c.frames.size - 1
        val loop = name != "intorev"
        val x = if (loop) t / c.seconds % 1 * last else min(1.0, t / c.seconds) * last
        val i = min(last - 1, x.toInt())
        val out = blend(c.frames[i].toDoubles(), c.frames[i + 1].toDoubles(), x - i)
        out[0] = if (loop) out[0] - c.mean[0] else 0.0
        out[1] = 0.0
        out[2] = if (loop) out[2] - c.mean[2] else 0.0
        return out
    }

    private fun blend(creature: Creature): DoubleArray {
        val now = sample(creature, clip, clipTime)
        val old = from
        if (fade >= 1 || old == null)
            return now
        return blend(snapshot ?: sample(creature, old, fromTime), now, smooth(0.0, 1.0, fade))
    }

    /** Between two frames; rotations the short way round */
    private fun blend(a: DoubleArray, b: DoubleArray, f: Double): DoubleArray {
        val out = DoubleArray(a.size) { mix(a[it], b[it], f) }
        for (s in 3 until a.size step 7) {
            if ((0..3).sumOf { a[s + it] * b[s + it] } < 0) {
                for (j in 0..3)
                    out[s + j] = mix(-a[s + j], b[s + j], f)
            }
        }
        return out
    }

    private fun bones(creature: Creature, o: Pose, place: DoubleArray): FloatArray {
        val f = blend(creature)
        val cy = cos(o.yaw)
        val sy = sin(o.yaw)
        val cp = cos(o.pitch)
        val sp = sin(o.pitch)
        val out = FloatArray(BONES * 16)
        for (n in 0 until BONES) {
            val k = 3 + 7 * n
            val length = sqrt((0..3).sumOf { f[k + it] * f[k + it] })
            val w = f[k] / length
            val x = f[k + 1] / length
            val y = f[k + 2] / length
            val z = f[k + 3] / length
            val columns = arrayOf(
                doubleArrayOf(1 - 2 * (y * y + z * z), 2 * (x * y + w * z), 2 * (x * z - w * y)),
                doubleArrayOf(2 * (x * y - w * z), 1 - 2 * (x * x + z * z), 2 * (y * z + w * x)),
                doubleArrayOf(2 * (x * z + w * y), 2 * (y * z - w * x), 1 - 2 * (x * x + y * y)),
                DoubleArray(3)
            )
            val rest = creature.rest[n]
            for (i in 0..2) {
                columns[3][i] = f[k + 4 + i] + f[i] * o.bob - CENTRE[i] -
                        (columns[0][i] * rest[0] + columns[1][i] * rest[1] + columns[2][i] * rest[2])
            }
            for ((c, v) in columns.withIndex()) {
                // the game's axes (z up) to the room's (y up), turned
                val vx = v[0] * cy - v[1] * sy
                val vz = -(v[0] * sy + v[1] * cy)
                val turned = doubleArrayOf(vx, v[2] * cp - vz * sp, v[2] * sp + vz * cp)
                for (i in 0..2)
                    out[n * 16 + c * 4 + i] = (turned[i] * SIZE + if (c == 3) place[i] else 0.0).toFloat()
                out[n * 16 + c * 4 + 3] = if (c == 3) 1f else 0f
            }
        }
        return out
    }

    companion object {
        private const val BONES = 5
        private val CLIPS = listOf("ready", "float", "intorev", "rev", "attack")
        private val CENTRE = doubleArrayOf(0.0, 0.0, -.05)
        private const val SIZE = .92
        private const val SPRING = 4.5
        private const val STEP = 1 / 240.0

        /** A time after which everything in a state has come to rest */
        private const val LONG = 1000.0

        private val HOME_PLACE = doubleArrayOf(-.1, .0, 1.3)

        /** Seconds after Play when the attack's sounds begin (its cry comes .38 s later, as the Metroid lunges) */
        private const val CRY_AT = .2
        private val CRY = Any()

        /** Through the middle of the door */
        private val PATH = arrayOf(
            doubleArrayOf(.45, .02, -1.7), doubleArrayOf(.1, -.1, -.75), doubleArrayOf(-.02, .02, .1),
            doubleArrayOf(-.2, .09, .95), HOME_PLACE
        )

        private fun path(u: Double): DoubleArray {
            val n = PATH.size - 1
            val x = clamp(u) * n
            val i = min(n - 1, x.toInt())
            val t = x - i
            fun at(j: Int) = PATH[j.coerceIn(0, n)]
            return DoubleArray(3) { k ->
                val a = at(i - 1)[k]
                val b = at(i)[k]
                val c = at(i + 1)[k]
                val d = at(i + 2)[k]
                .5 * (2 * b + (c - a) * t + (2 * a - 5 * b + 4 * c - d) * t * t + (3 * b - a - 3 * c + d) * t * t * t)
            }
        }

        private fun FloatArray.toDoubles() = DoubleArray(size) { this[it].toDouble() }
        private fun clamp(x: Double) = min(1.0, max(0.0, x))
        private fun mix(a: Double, b: Double, f: Double) = a + (b - a) * f
        private fun mix(a: DoubleArray, b: DoubleArray, f: Double) = DoubleArray(a.size) { mix(a[it], b[it], f) }
        private fun smooth(a: Double, b: Double, x: Double): Double {
            val t = clamp((x - a) / (b - a))
            return t * t * (3 - 2 * t)
        }

        private fun softer(v: Double): Double {
            val x = clamp(v)
            return x * x * x * (x * (6 * x - 15) + 10)
        }
    }
}
