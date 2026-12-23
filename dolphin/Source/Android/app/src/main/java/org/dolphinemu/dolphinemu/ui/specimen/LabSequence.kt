// SPDX-License-Identifier: GPL-2.0-or-later

package org.dolphinemu.dolphinemu.ui.specimen

import org.dolphinemu.dolphinemu.ui.specimen.Skeleton.Companion.blend
import org.dolphinemu.dolphinemu.ui.specimen.Skeleton.Companion.clamp
import org.dolphinemu.dolphinemu.ui.specimen.Skeleton.Companion.mix
import org.dolphinemu.dolphinemu.ui.specimen.Skeleton.Companion.smooth
import org.dolphinemu.dolphinemu.ui.specimen.Skeleton.Companion.softer
import org.dolphinemu.dolphinemu.ui.specimen.SpecimenSequence.State
import kotlin.math.PI
import kotlin.math.atan2
import kotlin.math.cos
import kotlin.math.exp
import kotlin.math.floor
import kotlin.math.hypot
import kotlin.math.max
import kotlin.math.min
import kotlin.math.pow
import kotlin.math.sin

/**
 * Prime Recomp: what is where on the Field lab screen at each moment: a Space Pirate at work, two parasites, a Metroid in a tank;
 * "scan the room" names them; on Play the lamps flicker, the pirate turns, raises his cannon and fires, and the flash is the cut into
 * the game. Made and checked as design/enemy/lab.html, whose numbers these are. Knows nothing of Android.
 */
class LabSequence : HomeScene {
    enum class Kind { PIRATE, PARASITE, METROID }

    /** One creature: bones as [Skeleton.matrices], place column-major 4 x 4 (game to room) */
    class Body(val kind: Kind, val bones: FloatArray, val place: FloatArray) {
        val inTank get() = kind == Kind.METROID
    }

    /** A name of the scan, on the 960 x 540 stage: the creature at (x, y), the label's bottom middle at (labelX, labelY) */
    class Tag(val name: Int, val x: Float, val y: Float, val labelX: Float, val labelY: Float, val alpha: Float, val drawn: Float)

    /** One picture */
    class Frame(
        val door: Float, val ring: Float, val lamp: Float, val dim: Float, val flash: Float, val clock: Float, val gun: Float,
        val burst: Float,
        /** The cannon's mouth, in the room */
        val muzzle: FloatArray,
        /** Empty without the creatures */
        val bodies: List<Body>,
        /** Shadows on the floor: per foot x, z, size, depth (5 x 4) */
        val feet: FloatArray,
        val tags: List<Tag>,
        /** The flash of the shot, over everything; centred on the muzzle (stage units) */
        val white: Float, val whiteX: Float, val whiteY: Float,
        override val black: Float, override val zoom: Float
    ) : SceneFrame() {
        override val pivotX get() = whiteX / 960
        override val pivotY get() = whiteY / 540
    }

    private class Creatures(val pirate: Skeleton, val parasite: Skeleton, val metroid: Skeleton) {
        val idleSeconds = IDLE.sumOf { pirate.clip(it).seconds }
        val walkWay: Double
        val muzzleBone: Int
        val muzzlePoint: DoubleArray
        val feet: IntArray

        init {
            val w = parasite.clip("walk").frames
            val r = parasite.root * 7 + 5
            walkWay = (w[w.size - 1][r] - w[0][r]) * BUG_SIZE

            // the cannon's mouth: the corner farthest ahead in the shooting pose
            val b = pirate.matrices(pirate.sample("aim", 0.0))
            var best = Double.NEGATIVE_INFINITY
            var bone = 0
            var point = DoubleArray(3)
            for (g in pirate.creature.groups) {
                val f = g.vertices
                for (i in f.indices step Creature.VERTEX_SIZE) {
                    if (f[i + 16] < .5) continue
                    val v = doubleArrayOf(f[i].toDouble(), f[i + 1].toDouble(), f[i + 2].toDouble())
                    val k = f[i + 14].toInt()
                    val y = boneRow(b, k, 1, v)
                    if (y > best) {
                        best = y
                        bone = k
                        point = v
                    }
                }
            }
            muzzleBone = bone
            muzzlePoint = point

            // feet: the lowest bone, and the lowest on the other side
            val q = pirate.sample("stand", 0.0)
            val low = (0 until pirate.bones).sortedBy { q[it * 7 + 6] }
            val a = low[0]
            feet = intArrayOf(a, low.first { (q[it * 7 + 4] > 0) != (q[a * 7 + 4] > 0) })
        }
    }

    private var creatures: Creatures? = null

    override val hearing = Hearing()

    /** Without all three the room stays empty */
    fun setCreatures(pirate: Skeleton?, parasite: Skeleton?, metroid: Skeleton?) {
        creatures = if (pirate != null && parasite != null && metroid != null &&
            pirate.has("stand", "look", "press", "talk1", "talk2", "alert2", "turn", "raise", "shoot", "aim") &&
            parasite.has("look", "walk", "run") && metroid.has("ready", "combat")
        ) Creatures(pirate, parasite, metroid) else null
    }

    override var still = false

    override var state = State.LATER
        private set

    override var time = 0.0
        private set

    private var clock = 0.0

    /** The clock when Play was pressed */
    private var played = 0.0

    /** Seconds since the scan began; negative: none */
    private var scan = -1.0
    private var skipped = false

    private class Look {
        var door = .72
        var ring = 1.0
        var lamp = 1.0
        var dim = 1.0
        var flash = 0.0
        var ui = 1.0
        var zoom = 1.0
        var black = 0.0
        var white = 0.0
        var gun = 0.0
        var burst = 0.0
    }

    override fun go(wanted: State, keep: Boolean) {
        val next = when (wanted) {
            State.LATER -> if (still) State.HOME else State.LATER
            State.PLAY -> State.PLAY
            else -> State.HOME
        }
        if (next == State.PLAY) {
            if (state == State.PLAY && time < AT_SHOT) return
            played = clock
        }
        if (next == State.LATER)
            clock = 0.0
        scan = -1.0
        state = next
        time = if (still) LONG else 0.0
        skipped = false
    }

    /** X: names the creatures for six seconds; again: ends that. Without animations: all names at once, until X again */
    fun scan() {
        if (state != State.HOME)
            return
        scan = if (still) (if (scan >= 0) -1.0 else SCAN_SHOWN) else if (scan >= 0 && scan < 6) 6.0 else 0.0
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
        if (scan >= 0) {
            scan += dt
            if (scan > 6.5) scan = -1.0
        }
        if (state == State.LATER && time > OPEN) {
            state = State.HOME
            time = 0.0
        }
    }

    override val playDone get() = state == State.PLAY && time > AT_SHOT + .45

    override val homeAlpha get() = if (state == State.HOME && skipped) smooth(0.0, .3, time) else look().ui
    override val barsAlpha get() = homeAlpha
    override val veilAlpha get() = homeAlpha

    // lamps: a few dips, never more than three a second (photosensitive players)
    private fun look(): Look {
        val t = time
        val o = Look()
        if (state == State.LATER) {
            o.lamp = clamp(.75 * smooth(.1, .16, t) - .6 * smooth(.2, .28, t) + .85 * smooth(.52, .62, t))
            o.ring = smooth(.55, 1.1, t)
            o.flash = .5 * bump(t, 1.12, .13)
            o.door = .72 * softer((t - .95) / 1.2)
            o.ui = smooth(1.1, 1.75, t)
        }
        if (state == State.PLAY) {
            val f = .8 * bump(t, .14, .07) + smooth(.48, .56, t) * (1 - .75 * bump(t, .82, .07))
            o.lamp = clamp(1 - f * .86)
            o.dim = 1 - .2 * clamp(f)
            o.ui = 1 - smooth(.05, .4, t)
            o.zoom = 1 + .2 * softer((t - .7) / (AT_SHOT - .7))
            o.gun = smooth(AT_HOLD - .1, AT_SHOT, t).pow(2)
            o.burst = if (t < AT_SHOT) 0.0 else smooth(AT_SHOT, AT_SHOT + .05, t)
            o.white = smooth(AT_SHOT + .03, AT_SHOT + .1, t)
            o.black = smooth(AT_SHOT + .13, AT_SHOT + .42, t)
        }
        return o
    }

    // ---- the creatures

    /** clip, clipTime, loop: the clip it is mostly showing, for its sounds */
    private class Posed(
        val q: DoubleArray, val place: DoubleArray, val skeleton: Skeleton, val clip: String, val clipTime: Double, val loop: Boolean
    ) {
        /** The root's place in the room */
        val mid get() = place.transform(doubleArrayOf(q[skeleton.root * 7 + 4], q[skeleton.root * 7 + 5], q[skeleton.root * 7 + 6]))
        fun bone(b: Int) = place.transform(doubleArrayOf(q[b * 7 + 4], q[b * 7 + 5], q[b * 7 + 6]))
    }

    /** His idle: clips that all start and end in the same upright pose, one after the other */
    private fun idle(c: Creatures, time: Double) = idleClip(c, time).let { (n, t) -> c.pirate.sample(n, t) }

    /** Which clip of the idle, and how far in */
    private fun idleClip(c: Creatures, time: Double): Pair<String, Double> {
        var t = time % c.idleSeconds
        for (n in IDLE) {
            val d = c.pirate.clip(n).seconds
            if (t < d) return n to t
            t -= d
        }
        return "stand" to 0.0
    }

    private fun pirate(c: Creatures): Posed {
        val m = c.pirate
        var yaw = PIRATE_YAW
        val q: DoubleArray
        if (state != State.PLAY) {
            q = idle(c, clock)
        } else {
            val t = time
            q = if (t < AT_TURN) {
                blend(idle(c, played + min(t, AT_ALERT)), m.sample("alert2", max(0.0, t - AT_ALERT)), softer(t / (AT_ALERT + .06)))
            } else if (t < AT_RAISE) {
                m.sample("turn", (t - AT_TURN) / (AT_RAISE - AT_TURN) * m.clip("turn").seconds)
            } else {
                // holds still, with a little of the aiming clip's shake
                val shot = if (t < AT_SHOT) m.sample("raise", t - AT_RAISE) else m.sample("shoot", t - AT_SHOT)
                blend(
                    shot, m.sample("aim", max(0.0, t - AT_HOLD) * .8, loop = true),
                    .12 * smooth(AT_HOLD, AT_HOLD + .2, t) * (1 - smooth(AT_SHOT - .15, AT_SHOT, t))
                )
            }
            // the turn clip brings 45 degrees itself; the rest comes while he springs round (both feet off the floor in the alert clip)
            val rest = PIRATE_AIM - PIRATE_YAW - PI / 4
            yaw = PIRATE_YAW + rest * softer((t - AT_ALERT - .05) / .55)
            if (t >= AT_RAISE) yaw += PI / 4
        }
        val t = time
        val (clip, clipTime) = when {
            state != State.PLAY -> idleClip(c, clock)
            t < AT_ALERT -> idleClip(c, played + t)
            t < AT_TURN -> "alert2" to t - AT_ALERT
            t < AT_RAISE -> "turn" to t - AT_TURN
            t < AT_SHOT -> "raise" to t - AT_RAISE
            else -> "shoot" to t - AT_SHOT
        }
        return Posed(q, placeInRoom(PIRATE_AT, yaw, PIRATE_SIZE), m, clip, clipTime, false)
    }

    /** Parasites walk a closed path, stop, look round; the steps follow the way covered, so the feet do not slide */
    private class Bug(val centre: DoubleArray, val radius: DoubleArray, val phase: Double, val dir: Double, val plan: Array<DoubleArray>) {
        /** Way covered after each 400th of the path */
        val table = DoubleArray(401)
        val length: Double
        val seconds = plan.sumOf { it[0] }
        val perWeight: Double

        init {
            var s = 0.0
            var lx = 0.0
            var lz = 0.0
            for (i in 0..400) {
                val a = phase + dir * i / 400 * 2 * PI
                val x = centre[0] + radius[0] * cos(a)
                val z = centre[1] + radius[1] * sin(a)
                if (i > 0) s += hypot(x - lx, z - lz)
                lx = x
                lz = z
                table[i] = s
            }
            length = s
            perWeight = s / plan.sumOf { it[1] }
        }
    }

    private class Walk(val way: Double, val speed: Double, val x: Double, val z: Double, val dx: Double, val dz: Double)

    private fun walk(b: Bug, clock: Double): Walk {
        var t = clock % b.seconds
        var s = floor(clock / b.seconds) * b.length
        var v = 0.0
        for (step in b.plan) {
            val d = step[0]
            val l = step[1] * b.perWeight
            if (t < d) {
                val x = clamp(t / d)
                s += l * (x - sin(2 * PI * x) / (2 * PI))
                v = l / d * (1 - cos(2 * PI * t / d))
                break
            }
            t -= d
            s += l
        }
        val m = (s % b.length + b.length) % b.length
        var i = b.table.indexOfFirst { it >= m }
        i = max(1, i)
        val f = (m - b.table[i - 1]) / (b.table[i] - b.table[i - 1])
        val a = b.phase + b.dir * (i - 1 + f) / 400 * 2 * PI
        return Walk(
            s, v, b.centre[0] + b.radius[0] * cos(a), b.centre[1] + b.radius[1] * sin(a), -sin(a) * b.radius[0] * b.dir,
            cos(a) * b.radius[1] * b.dir
        )
    }

    private fun parasite(c: Creatures, b: Bug): Posed {
        val m = c.parasite
        val run = if (state == State.PLAY) (time - .25).coerceIn(0.0, 9.0) else 0.0
        val p = walk(b, if (state == State.PLAY) played else clock)
        var yaw = atan2(-p.dx, -p.dz)
        var q = blend(
            m.sample("look", clock * .8 + b.phase, loop = true),
            m.sample("walk", p.way / c.walkWay * m.clip("walk").seconds, loop = true, still = true), smooth(.01, .14, p.speed)
        )
        var x = p.x
        var z = p.z
        val walking = smooth(.01, .14, p.speed) > .5
        var clip = if (walking) "walk" else "look"
        var clipTime = if (walking) p.way / c.walkWay * m.clip("walk").seconds else clock * .8 + b.phase
        if (run > 0) {
            val v = 1.5
            val r = run + .25 * (exp(-run / .25) - 1)
            var d = atan2(-.93, .37) - yaw
            d = atan2(sin(d), cos(d))
            val n = 24
            for (i in 0 until n) {
                val y = yaw + d * softer((i + .5) / n * run / .4)
                x -= sin(y) * v * r / n
                z -= cos(y) * v * r / n
            }
            yaw += d * softer(run / .4)
            val runTime = r * v / (7.9 * BUG_SIZE) * m.clip("run").seconds
            q = blend(q, m.sample("run", runTime, loop = true, still = true), smooth(0.0, .2, run))
            if (smooth(0.0, .2, run) > .5) {
                clip = "run"
                clipTime = runTime
            }
        }
        return Posed(q, placeInRoom(doubleArrayOf(x, FLOOR + .33 * BUG_SIZE, z), yaw, BUG_SIZE), m, clip, clipTime, true)
    }

    private fun metroid(c: Creatures): Posed {
        val m = c.metroid
        val t = clock
        val a = if (state == State.PLAY) smooth(.2, .7, time) else 0.0
        val r = m.root * 7
        val q = blend(m.sample("ready", t, loop = true), m.sample("combat", t * 1.5, loop = true), a)
        val mid = doubleArrayOf(q[r + 4], q[r + 5], q[r + 6])
        val yaw = 2.6 + .55 * sin(t * .23) + .2 * sin(t * .61 + 1)
        val p = doubleArrayOf(
            2.12 + .05 * sin(t * .37), -.15 + .13 * sin(t * .52) + .04 * sin(t * 1.1 + 2), 1 + .04 * cos(t * .31)
        )
        val at = doubleArrayOf(mix(p[0], 2.0, a), p[1] + .1 * a, mix(p[2], 1.1, a))
        val combat = a > .5
        return Posed(
            q, placeInRoom(at, mix(yaw, 2.75, a), .5, mid, .1 * sin(t * .4) - .12 * a), m, if (combat) "combat" else "ready",
            if (combat) t * 1.5 else t, true
        )
    }

    override fun frame(): Frame {
        val o = look()
        val c = creatures
        var muzzle = MUZZLE_ALONE
        val bodies = ArrayList<Body>()
        val feet = FloatArray(20)
        val tags = ArrayList<Tag>()
        if (c != null) {
            val p = pirate(c)
            val b = BUGS.map { parasite(c, it) }
            val m = metroid(c)
            val pb = c.pirate.matrices(p.q)
            bodies.add(Body(Kind.PIRATE, pb, p.place.toFloats()))
            for (x in b) bodies.add(Body(Kind.PARASITE, c.parasite.matrices(x.q), x.place.toFloats()))
            bodies.add(Body(Kind.METROID, c.metroid.matrices(m.q), m.place.toFloats()))
            muzzle = p.place.transform(boneOf(pb, c.muzzleBone, c.muzzlePoint))

            val pm = p.mid
            val bm = b.map { it.mid }
            fun hear(who: Any, x: Posed, mid: DoubleArray, level: Double) =
                hearing.hear(who, x.skeleton.creature, x.clip, x.clipTime, x.loop, level, (CAMERA.onStage(mid)[0] - 480) / 480 * .7)
            // (by ear on the Thor: the Metroid behind the tank's glass and the parasites' steps much quieter, the pirate a bit)
            hear(Kind.PIRATE, p, pm, .6)
            for ((n, x) in b.withIndex())
                hear(BUGS[n], x, bm[n], .3)
            hear(Kind.METROID, m, m.mid, .15)

            var i = 0
            fun foot(x: Double, z: Double, size: Double, depth: Double) {
                feet[i++] = x.toFloat(); feet[i++] = z.toFloat(); feet[i++] = size.toFloat(); feet[i++] = depth.toFloat()
            }
            for (f in c.feet) {
                val q = p.bone(f)
                foot(q[0], q[2], .2, .6 * clamp(1 - (q[1] - FLOOR - .12) * 3))
            }
            foot(pm[0], pm[2], .6, .3)
            for (x in bm) foot(x[0], x[2], .13, .5)

            if (scan >= 0) {
                val where = listOf(p.place.transform(doubleArrayOf(.0, .0, 2.75)), m.mid, bm[0], bm[1])
                for ((n, w) in where.withIndex()) {
                    val a = smooth(n * .18, n * .18 + .3, scan) * (1 - smooth(6.0, 6.4, scan))
                    val s = CAMERA.onStage(w)
                    val k = smooth(n * .18, n * .18 + .25, scan)
                    tags.add(
                        Tag(
                            n, s[0].toFloat(), s[1].toFloat(), (s[0] + TAG_SHIFT[n][0]).toFloat(), (s[1] + TAG_SHIFT[n][1]).toFloat(),
                            a.toFloat(), k.toFloat()
                        )
                    )
                }
            }
        }
        val mz = CAMERA.onStage(muzzle)
        return Frame(
            o.door.toFloat(), o.ring.toFloat(), o.lamp.toFloat(), o.dim.toFloat(), o.flash.toFloat(), clock.toFloat(), o.gun.toFloat(),
            o.burst.toFloat(), muzzle.toFloats(), bodies, feet, tags, o.white.toFloat(), mz[0].toFloat(), mz[1].toFloat(),
            o.black.toFloat(), o.zoom.toFloat()
        )
    }

    companion object {
        const val OPEN = 2.6

        /** The camera the room's pictures were made with (design/enemy/plates5.mjs) */
        val CAMERA = SceneCamera(doubleArrayOf(-.95, -.3, 6.5), doubleArrayOf(-.78, -.1, .0), 1.42)

        /** The key lamp, which casts the shadows */
        val LAMP = doubleArrayOf(-1.1, 1.55, 3.2)
        private const val LONG = 1000.0

        /** A moment of the scan when all four names are fully there */
        private const val SCAN_SHOWN = 1.0
        const val FLOOR = -1.62

        /** Seconds after Play */
        private const val AT_ALERT = .3
        private const val AT_TURN = 1.03
        private const val AT_RAISE = 1.5
        private const val AT_HOLD = 1.77
        const val AT_SHOT = 2.22

        private val PIRATE_AT = doubleArrayOf(-1.0, FLOOR, .9)
        private const val PIRATE_SIZE = .62
        private const val PIRATE_YAW = 1.72
        private const val PIRATE_AIM = PI

        /** Where the muzzle is taken to be without the creatures (only the zoom and the flash need it) */
        private val MUZZLE_ALONE = doubleArrayOf(-1.0, -.3, 1.4)

        private val IDLE = listOf(
            "stand", "press", "stand", "look", "stand", "stand", "talk2", "stand", "press", "press", "stand", "talk1", "look", "stand"
        )

        private const val BUG_SIZE = .3
        private val BUGS = listOf(
            Bug(
                doubleArrayOf(.22, 1.35), doubleArrayOf(.36, .24), 2.2, 1.0, arrayOf(
                    doubleArrayOf(2.6, .0), doubleArrayOf(2.2, .30), doubleArrayOf(4.4, .0), doubleArrayOf(3.4, .45),
                    doubleArrayOf(3.0, .0), doubleArrayOf(2.0, .25)
                )
            ),
            Bug(
                doubleArrayOf(1.14, 2.0), doubleArrayOf(.24, .17), .3, -1.0, arrayOf(
                    doubleArrayOf(4.2, .0), doubleArrayOf(3.0, .4), doubleArrayOf(3.2, .0), doubleArrayOf(2.4, .28),
                    doubleArrayOf(4.8, .0), doubleArrayOf(2.6, .32)
                )
            )
        )

        /** Where each name's label goes from its creature, stage units: pirate, Metroid, parasite, parasite */
        private val TAG_SHIFT = arrayOf(
            doubleArrayOf(-78.0, -78.0), doubleArrayOf(-64.0, -104.0), doubleArrayOf(-30.0, -62.0), doubleArrayOf(36.0, -74.0)
        )

        private fun boneRow(b: FloatArray, bone: Int, row: Int, v: DoubleArray): Double {
            val k = bone * 12 + row * 4
            return b[k] * v[0] + b[k + 1] * v[1] + b[k + 2] * v[2] + b[k + 3]
        }

        private fun boneOf(b: FloatArray, bone: Int, v: DoubleArray) = DoubleArray(3) { boneRow(b, bone, it, v) }

        private fun bump(t: Double, c: Double, w: Double) = exp(-((t - c) / w).pow(2))
    }
}
