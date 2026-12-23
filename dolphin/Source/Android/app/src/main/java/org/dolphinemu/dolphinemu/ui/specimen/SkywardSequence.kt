// SPDX-License-Identifier: GPL-2.0-or-later

package org.dolphinemu.dolphinemu.ui.specimen

import org.dolphinemu.dolphinemu.ui.specimen.Skeleton.Companion.mix
import org.dolphinemu.dolphinemu.ui.specimen.Skeleton.Companion.smooth
import org.dolphinemu.dolphinemu.ui.specimen.Skeleton.Companion.softer
import org.dolphinemu.dolphinemu.ui.specimen.SpecimenSequence.State
import kotlin.math.PI
import kotlin.math.atan
import kotlin.math.cos
import kotlin.math.exp
import kotlin.math.hypot
import kotlin.math.pow
import kotlin.math.sin

/**
 * Prime Recomp: what is where on the Skyward screen at each moment: the old gate, its ring, and Ridley flying past the moon now and
 * then; on Play he dives at the gate. Made and checked as design/enemy/skyward.html, whose numbers these are. Knows nothing of Android.
 */
class SkywardSequence : HomeScene {
    /** One picture */
    class Frame(
        val door: Float, val ring: Float, val dim: Float, val flash: Float, val shade: Float, val clock: Float,
        /** Ridley as often as he is to be seen (once, or twice while a flight ends as the dive begins) */
        val flights: List<Ridley>,
        override val black: Float, override val zoom: Float
    ) : SceneFrame() {
        override val pivotX get() = .659f
        override val pivotY get() = .504f
    }

    /** Bones: [Skeleton.matrices]; place: column-major 4 x 4, game to room */
    class Ridley(val bones: FloatArray, val place: FloatArray, val visible: Float)

    /**
     * A flight: the piece a..b (seconds) of a game clip, flown at speed v, turned by yaw, made `size` times as big, its point `mid`
     * (game units) put at `at` (the room: the gate is z = 0, outside is negative). level: takes that share of the bend (as seen
     * through the gate) out of the flight and turns the body along; the wingbeat's up and down stays. aim (from, to, x, y): between
     * these seconds of the clip the flight is steered to that point of the gate and stays there.
     */
    private class Flight(
        val clip: String, val a: Double, val b: Double, val v: Double, val yaw: Double, val pitch: Double, val size: Double,
        val mid: DoubleArray, val at: DoubleArray, val level: Double = .0, val aim: DoubleArray? = null
    ) {
        val seconds get() = (b - a) / v
        var bend: DoubleArray? = null
    }

    private class Seen(val flight: Flight, val clipTime: Double, val visible: Double)

    override val hearing = Hearing()

    /** Without him the sky stays empty */
    var ridley: Skeleton? = null
        set(value) {
            field = value?.takeIf { it.has("left", "right") }
        }

    override var still = false

    override var state = State.LATER
        private set

    override var time = 0.0
        private set

    /** Seconds of the flights' loop */
    private var flown = 0.0
    private var clock = 0.0
    private var skipped = false

    private class Look {
        var door = .92
        var ring = 1.0
        var dim = 1.0
        var flash = 0.0
        var ui = 1.0
        var zoom = 1.0
        var black = 0.0
        var shade = 0.0
    }

    override fun go(wanted: State, keep: Boolean) {
        val next = when (wanted) {
            State.LATER -> if (still) State.HOME else State.LATER
            State.PLAY -> State.PLAY
            else -> State.HOME
        }
        if (next == State.LATER)
            flown = 0.0
        state = next
        time = if (still) LONG else 0.0
        skipped = false
    }

    override fun skip(): Boolean {
        if (state != State.LATER)
            return false
        state = State.HOME
        time = 0.0
        skipped = true
        return true
    }

    override fun advance(dt: Double) {
        if (still)
            return
        clock += dt
        time += dt
        flown += dt
        if (state == State.LATER && time > OPEN) {
            state = State.HOME
            time = 0.0
        }
    }

    override val playDone get() = state == State.PLAY && time > HIT + .12

    override val homeAlpha get() = if (state == State.HOME && skipped) smooth(0.0, .3, time) else look().ui
    override val barsAlpha get() = homeAlpha
    override val veilAlpha get() = homeAlpha

    private fun look(): Look {
        val t = time
        val o = Look()
        if (state == State.LATER) {
            o.ring = smooth(.05, .6, t)
            o.door = .92 * softer((t - .45) / 1.25)
            o.dim = mix(.45, 1.0, smooth(0.0, .5, t))
            o.flash = .5 * exp(-((t - .62) / .13).pow(2))
            o.ui = smooth(1.15, 1.8, t)
        }
        if (state == State.PLAY) {
            o.ui = 1 - smooth(.05, .45, t)
            o.zoom = 1 + .16 * softer(t / HIT)
            o.flash = .35 * smooth(.1, 1.2, t)
            o.shade = smooth(1.2, 1.9, t)
            o.black = smooth(HIT, HIT + .09, t)
        }
        return o
    }

    private fun flying(): List<Seen> {
        val out = ArrayList<Seen>()
        for ((flight, start) in LOOP) {
            val t = flown % PERIOD - start
            val length = flight.seconds
            if (t > 0 && t < length)
                out.add(Seen(flight, flight.a + t * flight.v, smooth(0.0, .25, t) * smooth(length, length - .25, t)))
        }
        if (state == State.PLAY) {
            for (i in out.indices)
                out[i] = Seen(out[i].flight, out[i].clipTime, out[i].visible * (1 - smooth(0.0, .3, time)))
            val clipTime = DIVE.a + time * DIVE.v
            if (clipTime < DIVE.b)
                out.add(Seen(DIVE, clipTime, smooth(.05, .4, time)))
        }
        return out.filter { it.visible > .004 }
    }

    override fun frame(): Frame {
        val o = look()
        val r = ridley
        val flights = if (o.door > .02 && r != null) flying().map {
            val place = flightAt(r, it.flight, it.clipTime)
            // as loud as he is near (the dive at the gate: all of it); left or right as seen
            val at = place.transform(r.rootAt(it.flight.clip, it.clipTime))
            val near = (6 / hypot(hypot(at[0] - CAMERA.eye[0], at[1] - CAMERA.eye[1]), at[2] - CAMERA.eye[2])).coerceAtMost(1.0)
            val pan = (CAMERA.onStage(at)[0] - 480) / 480 * .7
            // his flights past the moon quieter than the game (by ear on the Thor), the dive as loud
            val dive = it.flight === DIVE
            hearing.hear(it.flight, r.creature, it.flight.clip, it.clipTime, false, it.visible * near * if (dive) 1.0 else FLIGHT_LEVEL, pan)
            // the dive: the cry of the game's chest attack (its clip from just before the cry, for the sounds alone)
            if (dive)
                hearing.hear(CRY, r.creature, "cry", CRY_FROM + time, false, it.visible * near * CRY_LEVEL, pan, hums = false)
            Ridley(r.matrices(r.sample(it.flight.clip, it.clipTime)), place.toFloats(), it.visible.toFloat())
        } else emptyList()
        return Frame(
            o.door.toFloat(), o.ring.toFloat(), o.dim.toFloat(), o.flash.toFloat(), o.shade.toFloat(), clock.toFloat(), flights,
            o.black.toFloat(), o.zoom.toFloat()
        )
    }

    // ---- placing the flights

    private fun place(f: Flight) = placeInRoom(f.at, f.yaw, f.size, f.mid, f.pitch)

    /** Where a point of the room is seen in the gate's plane, and how much nearer than that plane it is (1 / share of the way) */
    private fun through(p: DoubleArray): DoubleArray {
        val eye = CAMERA.eye
        val q = (-.13 - eye[2]) / (p[2] - eye[2])
        return doubleArrayOf(eye[0] + (p[0] - eye[0]) * q, eye[1] + (p[1] - eye[1]) * q, 1 / q)
    }

    private fun rootAt(r: Skeleton, f: Flight, g: DoubleArray, t: Double) = g.transform(r.rootAt(f.clip, t))

    /** Least squares: height as a curve of the third degree over the way across; the straight line is its tangent at the middle */
    private fun bend(r: Skeleton, f: Flight, g: DoubleArray): DoubleArray {
        val points = ArrayList<DoubleArray>()
        var t = f.a
        while (t < f.b) {
            val q = through(rootAt(r, f, g, t))
            if (hypot(q[0], q[1]) < 1.5)
                points.add(q)
            t += .05
        }
        val a = Array(4) { i ->
            DoubleArray(5) { j ->
                if (j < 4) points.sumOf { it[0].pow(i + j) } else points.sumOf { it[1] * it[0].pow(i) }
            }
        }
        for (i in 0..3) {
            val p = a[i][i]
            for (j in i..4) a[i][j] /= p
            for (k in 0..3) {
                if (k == i) continue
                val m = a[k][i]
                for (j in i..4) a[k][j] -= m * a[i][j]
            }
        }
        return DoubleArray(4) { a[it][4] }
    }

    private fun flightAt(r: Skeleton, f: Flight, t: Double): DoubleArray {
        val g = place(f)
        val aim = f.aim
        if (aim != null) {
            val q = through(rootAt(r, f, g, t))
            val k = softer((t - aim[0]) / (aim[1] - aim[0]))
            g[12] += (aim[2] - q[0]) * q[2] * k
            g[13] += (aim[3] - q[1]) * q[2] * k
            return g
        }
        if (f.level == 0.0)
            return g
        val c = f.bend ?: bend(r, f, g).also { f.bend = it }
        val root = rootAt(r, f, g, t)
        val q = through(root)
        val x = q[0].coerceIn(-1.5, 1.5)
        val dy = -(c[2] * x * x + c[3] * x * x * x) * f.level * q[2]
        val an = -atan(2 * c[2] * x + 3 * c[3] * x * x) * f.level
        val cs = cos(an)
        val sn = sin(an)
        val o = g.copyOf()
        for (k in 0..3) {
            val last = k == 3
            val x0 = g[k * 4] - if (last) root[0] else .0
            val y0 = g[k * 4 + 1] - if (last) root[1] else .0
            o[k * 4] = x0 * cs - y0 * sn + if (last) root[0] else .0
            o[k * 4 + 1] = x0 * sn + y0 * cs + if (last) root[1] + dy else .0
        }
        return o
    }

    companion object {
        /** Seconds of the app's start, and from Play to black */
        const val OPEN = 2.4
        const val HIT = 1.98
        private const val LONG = 1000.0
        private const val PERIOD = 12.0

        /** How loud the flights past the moon are, of what the game's levels give */
        private const val FLIGHT_LEVEL = .6

        /** Where the cry clip is heard from at Play (its cry at 3.2 s: .45 s into the dive; by ear on the Thor) */
        private const val CRY_FROM = 2.75

        /** How loud the cry is, of what the game's levels give (by ear on the Thor) */
        private const val CRY_LEVEL = 1.5
        private val CRY = Any()

        /** The camera the gate's pictures were made with (design/enemy/plates4.mjs) */
        val CAMERA = SceneCamera(doubleArrayOf(-1.1, -.45, 4.1), doubleArrayOf(-.93, .0, .0), 1.3)

        private val ACROSS = Flight(
            "left", 1.9, 8.2, .9, -PI / 2, .0, .12, doubleArrayOf(-119.0, -100.0, 35.0), doubleArrayOf(2.2, 1.45, -7.0), level = .9
        )
        private val BACK = Flight(
            "right", 1.5, 8.0, .85, PI / 2, .0, .085, doubleArrayOf(117.0, -92.0, 31.0), doubleArrayOf(3.1, 2.0, -10.5)
        )
        private val DIVE = Flight(
            "left", 8.3, 10.45, .95, 3.1, -.1, .19, doubleArrayOf(-34.6, -43.6, 7.7), doubleArrayOf(.12, .05, -1.75),
            aim = doubleArrayOf(9.45, 10.0, .1, .12)
        )

        /** Which flight starts when, seconds */
        private val LOOP = listOf(ACROSS to .25, BACK to 7.1)
    }
}
