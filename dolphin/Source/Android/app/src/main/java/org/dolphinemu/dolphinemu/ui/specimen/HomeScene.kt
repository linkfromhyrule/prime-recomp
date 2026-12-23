// SPDX-License-Identifier: GPL-2.0-or-later

package org.dolphinemu.dolphinemu.ui.specimen

import org.dolphinemu.dolphinemu.ui.specimen.SpecimenSequence.State
import kotlin.math.sqrt

/** Prime Recomp: the three designs of the start screen. The first start is always Specimen, later ones take turns */
enum class HomeDesign {
    SPECIMEN, SKYWARD, FIELD_LAB;

    /** The creature files (Creatures.h) it needs */
    val creatures
        get() = when (this) {
            SPECIMEN -> listOf("metroid")
            SKYWARD -> listOf("ridley")
            FIELD_LAB -> listOf("pirate", "parasite", "metroid")
        }

    /** The start of its sound files' names (Sounds.cpp): <sound>_music.wav, <sound>_ambience.wav */
    val sound
        get() = when (this) {
            SPECIMEN -> "specimen"
            SKYWARD -> "skyward"
            FIELD_LAB -> "lab"
        }

    /**
     * How loud its sound plays next to Specimen's (by ear on the Thor: Meta Ridley's and the Pirates' tracks are louder recordings
     * than the Mines'; their average levels are 1.7 and 1.3 times as high)
     */
    val loudness
        get() = when (this) {
            SPECIMEN -> 1f
            SKYWARD -> .7f
            FIELD_LAB -> .8f
        }
}

/**
 * Prime Recomp: what moves on one design of the start screen. Knows nothing of Android. Skyward and Field lab only know
 * [LATER][State.LATER] (the app starts), [HOME][State.HOME] and [PLAY][State.PLAY]: everything else is Specimen's.
 */
interface HomeScene {
    val state: State

    /** Seconds in this state */
    val time: Double

    /** Android's "remove animations": nothing moves by itself, and the entrances are left out */
    var still: Boolean

    fun go(wanted: State, keep: Boolean = true)

    /** A button or a tap during an entrance; true: it was one */
    fun skip(): Boolean

    fun advance(dt: Double)

    /** Play is over: the screen is black */
    val playDone: Boolean

    /** A picture; also tells [hearing] what the creatures in it sound like */
    fun frame(): SceneFrame

    /** The creatures' sounds, filled by [frame] */
    val hearing: Hearing

    // How visible the parts of the interface are
    val discAlpha get() = 0.0
    val readingAlpha get() = 0.0
    val preparingAlpha get() = 0.0
    val homeAlpha: Double
    val barsAlpha: Double
    val veilAlpha: Double
}

/** One picture of a design; each has its own, with what its renderer needs */
abstract class SceneFrame {
    abstract val black: Float
    abstract val zoom: Float

    /** Where the zoom is centred, as a share of the picture */
    open val pivotX = .5f
    open val pivotY = .5f
}

/** A camera that looks from eye to target (y up), as the prototypes make them */
class SceneCamera(eye: DoubleArray, target: DoubleArray, val lens: Double) {
    val eye = eye.copyOf()
    val ahead = normal(DoubleArray(3) { target[it] - eye[it] })
    val right = normal(cross(ahead, doubleArrayOf(.0, 1.0, .0)))
    val up = cross(right, ahead)

    /** Column-major view and projection for a picture of the given shape */
    fun matrix(aspect: Double, near: Double, far: Double) = view(eye, right, up, ahead, lens * 2 / aspect, lens * 2, near, far)

    /** Where a point is on the 960 x 540 stage */
    fun onStage(p: DoubleArray): DoubleArray {
        val d = DoubleArray(3) { p[it] - eye[it] }
        val k = dot(d, ahead)
        return doubleArrayOf(480 + dot(d, right) / k * lens * 540, 270 - dot(d, up) / k * lens * 540)
    }

    companion object {
        fun view(
            e: DoubleArray, u: DoubleArray, v: DoubleArray, w: DoubleArray, fx: Double, fy: Double, near: Double, far: Double
        ): FloatArray {
            val a = (far + near) / (far - near)
            val b = -2 * far * near / (far - near)
            val rows = arrayOf(
                doubleArrayOf(u[0] * fx, u[1] * fx, u[2] * fx, -dot(u, e) * fx),
                doubleArrayOf(v[0] * fy, v[1] * fy, v[2] * fy, -dot(v, e) * fy),
                doubleArrayOf(w[0] * a, w[1] * a, w[2] * a, -dot(w, e) * a + b),
                doubleArrayOf(w[0], w[1], w[2], -dot(w, e))
            )
            return FloatArray(16) { rows[it % 4][it / 4].toFloat() }
        }

        fun dot(a: DoubleArray, b: DoubleArray) = a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
        fun cross(a: DoubleArray, b: DoubleArray) =
            doubleArrayOf(a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])

        fun normal(a: DoubleArray) = sqrt(dot(a, a)).let { l -> DoubleArray(3) { a[it] / if (l == 0.0) 1.0 else l } }
    }
}

/**
 * The game's axes (x right, y ahead, z up) into the room's: turned by yaw, tipped by pitch, made `size` times as big, the game's point
 * `mid` put at `at`. Column-major 4 x 4.
 */
fun placeInRoom(at: DoubleArray, yaw: Double, size: Double, mid: DoubleArray = DoubleArray(3), pitch: Double = 0.0): DoubleArray {
    val c = kotlin.math.cos(yaw)
    val n = kotlin.math.sin(yaw)
    val cp = kotlin.math.cos(pitch)
    val sp = kotlin.math.sin(pitch)
    fun r(v: DoubleArray): DoubleArray {
        val x = v[0] * c - v[1] * n
        val y = v[2]
        val z = -(v[0] * n + v[1] * c)
        return doubleArrayOf(x * size, (y * cp - z * sp) * size, (y * sp + z * cp) * size)
    }
    val o = r(mid)
    val x = r(doubleArrayOf(1.0, .0, .0))
    val y = r(doubleArrayOf(.0, 1.0, .0))
    val z = r(doubleArrayOf(.0, .0, 1.0))
    return doubleArrayOf(
        x[0], x[1], x[2], .0, y[0], y[1], y[2], .0, z[0], z[1], z[2], .0, at[0] - o[0], at[1] - o[1], at[2] - o[2], 1.0
    )
}

/** A point through a column-major 4 x 4 */
fun DoubleArray.transform(v: DoubleArray) = DoubleArray(3) { j -> this[j] * v[0] + this[4 + j] * v[1] + this[8 + j] * v[2] + this[12 + j] }

fun DoubleArray.toFloats() = FloatArray(size) { this[it].toFloat() }
