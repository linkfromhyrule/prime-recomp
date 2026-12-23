// SPDX-License-Identifier: GPL-2.0-or-later

package org.dolphinemu.dolphinemu.ui.specimen

import kotlin.math.max
import kotlin.math.min
import kotlin.math.sqrt

/**
 * Prime Recomp: poses of a creature with its whole skeleton, worked out as in design/enemy/skyward.html and lab.html (the Specimen
 * screen has its own, in SpecimenSequence). A pose: per bone its rotation w x y z and its place in the model, 7 numbers. Knows nothing
 * of Android.
 */
class Skeleton(val creature: Creature) {
    val bones = creature.rest.size
    val root = creature.root

    /** A clip with its places in the model (the file keeps them relative to the root) */
    class Clip(val seconds: Double, val frames: Array<DoubleArray>)

    private val clips = creature.clips.mapValues { (_, c) ->
        Clip(c.seconds.toDouble(), Array(c.frames.size) { i ->
            val f = c.frames[i]
            DoubleArray(bones * 7) { k -> f[3 + k].toDouble() + if (k % 7 >= 4) f[k % 7 - 4] else 0f }
        })
    }

    fun has(vararg names: String) = names.all(clips::containsKey)

    fun clip(name: String) = clips.getValue(name)

    /**
     * Places through a smooth curve, turns in a straight line between the clip's steps. still: the way forward (the root's y) is taken
     * out, for a walk that is moved along by other means.
     */
    fun sample(name: String, time: Double, loop: Boolean = false, still: Boolean = false): DoubleArray {
        val c = clip(name)
        val d = c.frames
        val n = d.size
        val t = if (loop) (time % c.seconds + c.seconds) % c.seconds else time
        val x = clamp(t / c.seconds) * (n - 1)
        val i = min(n - 2, x.toInt())
        val f = x - i
        fun at(j: Int) = d[j.coerceIn(0, n - 1)]
        val p0 = at(i - 1)
        val p1 = at(i)
        val p2 = at(i + 1)
        val p3 = at(i + 2)
        val h0 = -.5 * f + f * f - .5 * f * f * f
        val h1 = 1 - 2.5 * f * f + 1.5 * f * f * f
        val h2 = .5 * f + 2 * f * f - 1.5 * f * f * f
        val h3 = -.5 * f * f + .5 * f * f * f
        val out = DoubleArray(bones * 7)
        for (k in out.indices step 7) {
            var s = 0.0
            for (j in 0..3) s += p1[k + j] * p2[k + j]
            val sign = if (s < 0) -1.0 else 1.0
            var l = 0.0
            for (j in 0..3) {
                out[k + j] = p1[k + j] * (1 - f) + p2[k + j] * f * sign
                l += out[k + j] * out[k + j]
            }
            l = sqrt(l)
            for (j in 0..3) out[k + j] /= l
            for (j in 4..6) out[k + j] = p0[k + j] * h0 + p1[k + j] * h1 + p2[k + j] * h2 + p3[k + j] * h3
        }
        if (still) {
            val r = root * 7 + 5
            val y = d[0][r] + (d[n - 1][r] - d[0][r]) * x / (n - 1)
            for (k in out.indices step 7) out[k + 5] -= y
        }
        return out
    }

    /** The root's place at second t of a clip, in a straight line between its steps */
    fun rootAt(name: String, t: Double): DoubleArray {
        val c = clip(name)
        val n = c.frames.size
        val x = clamp(t / c.seconds) * (n - 1)
        val i = min(n - 2, x.toInt())
        val k = root * 7 + 4
        return DoubleArray(3) { j -> mix(c.frames[i][k + j], c.frames[i + 1][k + j], x - i) }
    }

    /** Matrices for the shaders: per bone three rows of four (vec4 B[3 * bones]) */
    fun matrices(q: DoubleArray): FloatArray {
        val out = FloatArray(bones * 12)
        for (b in 0 until bones) {
            val k = b * 7
            val w = q[k]
            val x = q[k + 1]
            val y = q[k + 2]
            val z = q[k + 3]
            val m = arrayOf(
                doubleArrayOf(1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)),
                doubleArrayOf(2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)),
                doubleArrayOf(2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y))
            )
            val v = creature.rest[b]
            for (j in 0..2) {
                for (c in 0..2) out[b * 12 + j * 4 + c] = m[j][c].toFloat()
                out[b * 12 + j * 4 + 3] = (q[k + 4 + j] - (m[j][0] * v[0] + m[j][1] * v[1] + m[j][2] * v[2])).toFloat()
            }
        }
        return out
    }

    companion object {
        /** Between two poses; rotations the short way round */
        fun blend(a: DoubleArray, b: DoubleArray, w: Double): DoubleArray {
            if (w <= 0) return a
            if (w >= 1) return b
            val out = DoubleArray(a.size)
            for (k in a.indices step 7) {
                var s = 0.0
                for (j in 0..3) s += a[k + j] * b[k + j]
                val sign = if (s < 0) -1.0 else 1.0
                var l = 0.0
                for (j in 0..3) {
                    out[k + j] = a[k + j] * (1 - w) + b[k + j] * w * sign
                    l += out[k + j] * out[k + j]
                }
                l = sqrt(l)
                for (j in 0..3) out[k + j] /= l
                for (j in 4..6) out[k + j] = mix(a[k + j], b[k + j], w)
            }
            return out
        }

        /** Numbers per vertex after [finer]: position, normal, four texture coordinates, bone 1, bone 2, weight of bone 1 */
        const val FINER_SIZE = Creature.VERTEX_SIZE

        /** Skyward: every triangle whose corners all hang on the same two bones in four (weights can be mixed there) */
        fun finer(vertices: FloatArray): FloatArray {
            val k = Creature.VERTEX_SIZE
            val out = ArrayList<Float>(vertices.size * 3)
            val q = Array(3) { DoubleArray(k) }
            fun put(v: DoubleArray) = v.forEach { out.add(it.toFloat()) }
            for (i in vertices.indices step 3 * k) {
                for (c in 0..2) {
                    for (j in 0 until k) q[c][j] = vertices[i + c * k + j].toDouble()
                    val l = sqrt(q[c][3] * q[c][3] + q[c][4] * q[c][4] + q[c][5] * q[c][5]).let { if (it == 0.0) 1.0 else it }
                    for (j in 3..5) q[c][j] /= l
                }
                if (!q.all { it[14] == q[0][14] && it[15] == q[0][15] }) {
                    q.forEach(::put)
                    continue
                }
                fun at(x: Int, y: Int): DoubleArray {
                    val a = x / 2.0
                    val b = y / 2.0
                    val o = DoubleArray(k) { j -> q[0][j] * (1 - a - b) + q[1][j] * a + q[2][j] * b }
                    o[14] = q[0][14]
                    o[15] = q[0][15]
                    return o
                }
                for (a in 0 until 2) {
                    for (b in 0 until 2 - a) {
                        put(at(a, b)); put(at(a + 1, b)); put(at(a, b + 1))
                        if (a + b < 1) {
                            put(at(a + 1, b)); put(at(a + 1, b + 1)); put(at(a, b + 1))
                        }
                    }
                }
            }
            return out.toFloatArray()
        }

        /** Numbers per vertex after [rounder]: position, normal, four texture coordinates, four weights, four bones */
        const val ROUNDER_SIZE = 22

        /**
         * Field lab: every triangle in four, rounded (Phong tessellation in the rest pose). A new corner lies on an edge, so it hangs on
         * at most four bones and both neighbours agree.
         */
        fun rounder(vertices: FloatArray): FloatArray {
            val k = Creature.VERTEX_SIZE
            class Corner(val v: DoubleArray, val w: LinkedHashMap<Int, Double>)

            fun corner(i: Int): Corner {
                val v = DoubleArray(14) { vertices[i + it].toDouble() }
                val l = sqrt(v[3] * v[3] + v[4] * v[4] + v[5] * v[5]).let { if (it == 0.0) 1.0 else it }
                for (j in 3..5) v[j] /= l
                val w = LinkedHashMap<Int, Double>()
                val a = vertices[i + 14].toInt()
                val b = vertices[i + 15].toInt()
                w[a] = vertices[i + 16].toDouble()
                w[b] = (w[b] ?: 0.0) + 1 - vertices[i + 16]
                return Corner(v, w)
            }

            fun half(a: Corner, b: Corner): Corner {
                val v = DoubleArray(14) { (a.v[it] + b.v[it]) / 2 }
                val q = DoubleArray(3)
                for (t in arrayOf(a, b)) {
                    val d = (0..2).sumOf { (v[it] - t.v[it]) * t.v[3 + it] }
                    for (j in 0..2) q[j] += .5 * (v[j] - d * t.v[3 + j])
                }
                for (j in 0..2) v[j] = v[j] * .35 + q[j] * .65
                val w = LinkedHashMap<Int, Double>()
                for (t in arrayOf(a, b)) for ((i, x) in t.w) w[i] = (w[i] ?: 0.0) + x / 2
                return Corner(v, w)
            }

            val out = FloatArray(vertices.size / k * 4 * ROUNDER_SIZE)
            var at = 0
            fun emit(vararg corners: Corner) {
                for (c in corners) {
                    for (x in c.v) out[at++] = x.toFloat()
                    val e = c.w.entries.filter { it.value > 0 }
                    for (j in 0..3) out[at++] = (e.getOrNull(j)?.value ?: 0.0).toFloat()
                    for (j in 0..3) out[at++] = (e.getOrNull(j)?.key ?: 0).toFloat()
                }
            }
            for (i in vertices.indices step 3 * k) {
                val a = corner(i)
                val b = corner(i + k)
                val c = corner(i + 2 * k)
                val ab = half(a, b)
                val bc = half(b, c)
                val ca = half(c, a)
                emit(a, ab, ca, ab, b, bc, ca, bc, c, ab, bc, ca)
            }
            return out
        }

        fun clamp(x: Double) = min(1.0, max(0.0, x))
        fun mix(a: Double, b: Double, f: Double) = a + (b - a) * f
        fun smooth(a: Double, b: Double, x: Double): Double {
            val t = clamp((x - a) / (b - a))
            return t * t * (3 - 2 * t)
        }

        fun softer(v: Double): Double {
            val x = clamp(v)
            return x * x * x * (x * (6 * x - 15) + 10)
        }
    }
}
