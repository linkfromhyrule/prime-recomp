// SPDX-License-Identifier: GPL-2.0-or-later

package org.dolphinemu.dolphinemu.ui.specimen

import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.zip.CRC32
import kotlin.math.sqrt

/**
 * Prime Recomp: a creature read from the player's disc, as Core/PrimeRecomp/Creatures.h describes the file.
 */
class Creature(
    /** Rest position per bone */
    val rest: Array<FloatArray>,
    /** The bone that carries the others */
    val root: Int,
    val clips: Map<String, Clip>,
    /** The game's sounds of its clips ([Clip.events]): samples, and the sounds that play them */
    val samples: List<Sample>,
    val sounds: List<Sound>,
    val textures: List<Texture>,
    val materials: List<Material>,
    val groups: List<Group>
) {
    /** Each frame: the root's place (3), then per bone its rotation w x y z and its place relative to the root's */
    class Clip(val seconds: Float, val frames: Array<FloatArray>, val events: List<Event> = emptyList()) {
        /** The root's average place */
        val mean = DoubleArray(3) { k -> frames.sumOf { it[k].toDouble() } / frames.size }
    }

    /** Mono; loopLength 0: plays once */
    class Sample(val rate: Int, val loopStart: Int, val loopLength: Int, val pcm: ShortArray)

    /** One way a sound plays (one of its variants is chosen by weight): pitch a whole number of semitones from low to high */
    class Variant(val sample: Int, val weight: Float, val volume: Float, val low: Float, val high: Float, val delay: Float)

    class Sound(val variants: List<Variant>)

    /** A sound at a moment of a clip; looped: it goes on while the clip plays (if its sample loops) */
    class Event(val time: Float, val sound: Int, val looped: Boolean)

    /** Whether a sound goes on by itself (the samples of all its variants loop) */
    fun loops(sound: Int) = sounds[sound].variants.all { samples[it.sample].loopLength > 0 }

    class Texture(val width: Int, val height: Int, val pixels: ByteBuffer)

    class Material(val flags: Int, /** GX blend factor */ val destination: Int, val textures: IntArray, val glsl: String) {
        val isBlended get() = flags and 16 != 0
        val isCutOut get() = flags and 32 != 0
        /** Blended by adding (GX_BL_ONE) */
        val isAdded get() = isBlended && destination == 1
    }

    /** Triangles; [VERTEX_SIZE] numbers per vertex: position 3, normal 3, four texture coordinates 8, bone 1, bone 2, weight of bone 1 */
    class Group(val material: Int, val vertices: FloatArray)

    companion object {
        const val VERTEX_SIZE = 17
        private const val VERSION = 4
        private const val HEADER_SIZE = 16

        /** null if the file is not there, damaged or of another version: the screen then goes without the creature */
        fun read(file: File): Creature? = try {
            parse(ByteBuffer.wrap(file.readBytes()).order(ByteOrder.LITTLE_ENDIAN))
        } catch (_: java.io.IOException) {
            null
        } catch (_: RuntimeException) {
            null // (past the end of the data, sizes that make no sense)
        }

        private fun parse(b: ByteBuffer): Creature {
            require(b.int == 0x4d524850 && b.int == VERSION && b.int == b.capacity()) // "PHRM"
            val crc = CRC32()
            crc.update(b.array(), HEADER_SIZE, b.capacity() - HEADER_SIZE)
            require(b.int == crc.value.toInt())

            val bones = count(b, 12)
            val root = b.int
            require(root in 0 until bones)
            val rest = Array(bones) { floats(b, 3) }
            val samples = List(count(b, 16)) {
                val rate = b.int
                val loopStart = b.int
                val loopLength = b.int
                val pcm = ShortArray(count(b, 2))
                require(rate in 4000..48000 && pcm.size >= 2 && loopStart >= 0 && loopLength >= 0 && loopLength <= pcm.size - loopStart)
                b.asShortBuffer().get(pcm)
                b.position(b.position() + (pcm.size * 2 + 3 and 3.inv()))
                Sample(rate, loopStart, loopLength, pcm)
            }
            val sounds = List(count(b, 4)) {
                Sound(List(count(b, 24)) {
                    val v = Variant(b.int, b.float, b.float, b.float, b.float, b.float)
                    require(v.sample in samples.indices && v.weight > 0 && v.low <= v.high && v.delay in 0f..5f)
                    v
                }.also { require(it.isNotEmpty()) })
            }
            val clips = List(count(b, 12)) {
                val name = text(b)
                val seconds = b.float
                val frames = Array(count(b, bones * 28)) { frame(floats(b, bones * 7), bones, root) }
                require(frames.size >= 2)
                val events = List(count(b, 12)) {
                    val e = Event(b.float, b.int, b.int != 0)
                    require(e.sound in sounds.indices && e.time >= 0)
                    e
                }
                name to Clip(seconds, frames, events)
            }.toMap()
            val textures = List(count(b, 8)) {
                val width = b.int
                val height = b.int
                require(width in 1..1024 && height in 1..1024)
                val pixels = ByteBuffer.allocateDirect(width * height * 4)
                pixels.put(b.array(), b.position(), pixels.capacity()).position(0)
                b.position(b.position() + pixels.capacity())
                Texture(width, height, pixels)
            }
            val materials = List(count(b, 20)) {
                val flags = b.int
                b.int // source factor
                val destination = b.int
                val used = IntArray(count(b, 4)) { b.int }
                require(used.all { it in textures.indices })
                Material(flags, destination, used, text(b))
            }
            val groups = List(count(b, 8)) {
                val material = b.int
                require(material in materials.indices)
                val vertices = floats(b, count(b, VERTEX_SIZE * 4) * VERTEX_SIZE)
                for (i in vertices.indices step VERTEX_SIZE)
                    require(vertices[i + 14].toInt() in 0 until bones && vertices[i + 15].toInt() in 0 until bones)
                Group(material, vertices)
            }
            return Creature(rest, root, clips, samples, sounds, textures, materials, groups)
        }

        private fun frame(poses: FloatArray, bones: Int, root: Int): FloatArray {
            val out = FloatArray(3 + 7 * bones)
            for (k in 0..2)
                out[k] = poses[root * 7 + 4 + k]
            for (i in poses.indices)
                out[3 + i] = if (i % 7 >= 4) poses[i] - out[i % 7 - 4] else poses[i]
            return out
        }

        private fun count(b: ByteBuffer, size: Int): Int {
            val n = b.int
            require(n >= 0 && n.toLong() * size <= b.remaining())
            return n
        }

        private fun floats(b: ByteBuffer, n: Int): FloatArray {
            val out = FloatArray(n)
            b.asFloatBuffer().get(out)
            b.position(b.position() + n * 4)
            return out
        }

        private fun text(b: ByteBuffer): String {
            val length = count(b, 1)
            val s = String(b.array(), b.position(), length, Charsets.UTF_8)
            b.position(b.position() + (length + 3 and 3.inv()))
            return s
        }

        /** Numbers per vertex after [smooth] */
        const val SMOOTH_SIZE = 19

        /**
         * The group with every triangle cut into 16 that bulge out along the normals (the models are coarse for a whole screen).
         * Per vertex: position, normal, texture coordinates as before, then a weight for each of 5 bones.
         */
        fun smooth(vertices: FloatArray): FloatArray {
            val corners = Array(3) { DoubleArray(SMOOTH_SIZE) }
            val triangles = vertices.size / (3 * VERTEX_SIZE)
            val out = FloatArray(triangles * CUTS * CUTS * 3 * SMOOTH_SIZE)
            var at = 0

            fun put(x: Int, y: Int) {
                val a = x.toDouble() / CUTS
                val b = y.toDouble() / CUTS
                val share = doubleArrayOf(1 - a - b, a, b)
                val v = DoubleArray(SMOOTH_SIZE) { j -> corners[0][j] * share[0] + corners[1][j] * share[1] + corners[2][j] * share[2] }
                val bulge = DoubleArray(3)
                for (c in 0..2) {
                    val t = corners[c]
                    val d = (0..2).sumOf { (v[it] - t[it]) * t[3 + it] }
                    for (m in 0..2)
                        bulge[m] += share[c] * (v[m] - d * t[3 + m])
                }
                for (m in 0..2)
                    v[m] = v[m] * .3 + bulge[m] * .7
                for (x1 in v)
                    out[at++] = x1.toFloat()
            }

            for (t in 0 until triangles) {
                for (c in 0..2) {
                    val from = (t * 3 + c) * VERTEX_SIZE
                    val v = corners[c]
                    v.fill(0.0)
                    for (i in 0 until 14)
                        v[i] = vertices[from + i].toDouble()
                    val length = sqrt(v[3] * v[3] + v[4] * v[4] + v[5] * v[5]).let { if (it == 0.0) 1.0 else it }
                    for (i in 3..5)
                        v[i] /= length
                    val weight = vertices[from + 16].toDouble()
                    v[14 + vertices[from + 14].toInt()] += weight
                    v[14 + vertices[from + 15].toInt()] += 1 - weight
                }
                for (a in 0 until CUTS) {
                    for (b in 0 until CUTS - a) {
                        put(a, b)
                        put(a + 1, b)
                        put(a, b + 1)
                        if (a + b < CUTS - 1) {
                            put(a + 1, b)
                            put(a + 1, b + 1)
                            put(a, b + 1)
                        }
                    }
                }
            }
            return out
        }

        private const val CUTS = 4
    }
}
