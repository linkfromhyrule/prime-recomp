// SPDX-License-Identifier: GPL-2.0-or-later

package org.dolphinemu.dolphinemu.ui.specimen

import android.content.res.AssetManager
import android.opengl.GLES30.*
import org.dolphinemu.dolphinemu.ui.specimen.HomeGl.Program
import org.dolphinemu.dolphinemu.utils.Log
import java.nio.ByteBuffer
import java.nio.ByteOrder
import kotlin.math.sqrt

/**
 * Prime Recomp: draws the Specimen screen's room and Metroid at [WIDTH] x [HEIGHT]. Measured on the AYN Thor before it was built
 * (notes/2026-12-08-b1-redesigns.md): 6.7 ms per picture.
 */
class SpecimenRenderer(private val assets: AssetManager) : SceneRenderer {
    /** Set from any thread, also after the surface is there */
    @Volatile
    var creature: Creature? = null

    private lateinit var room: Program
    private lateinit var dust: Program
    private val rooms = IntArray(4)
    private var empty = 0
    private var loaded: Creature? = null
    private var parts = emptyList<Part>()
    private var textures = IntArray(0)

    private class Part(
        val program: Program, val vertexArray: Int, val vertices: Int, val textures: IntArray, val blended: Boolean
    )

    override fun forget() {
        loaded = null
        parts = emptyList()
        textures = IntArray(0)
    }

    override fun release() {
        HomeGl.deleteTextures(rooms)
        HomeGl.deleteTextures(textures)
        for (part in parts) {
            part.program.delete()
            glDeleteVertexArrays(1, intArrayOf(part.vertexArray), 0)
        }
        room.delete()
        dust.delete()
        glDeleteVertexArrays(1, intArrayOf(empty), 0)
        forget()
    }

    override fun load() {
        room = Program(SpecimenShaders.ROOM_VERTEX, SpecimenShaders.ROOM_FRAGMENT)
        dust = Program(SpecimenShaders.DUST_VERTEX, SpecimenShaders.DUST_FRAGMENT)
        rooms[0] = HomeGl.pictures(assets, "specimen/door-lit", DOOR_SIZE, DOOR_SIZE, 91)
        rooms[1] = HomeGl.pictures(assets, "specimen/door-dark", DOOR_SIZE, DOOR_SIZE, 61)
        rooms[2] = HomeGl.pictures(assets, "specimen/room-lit", WIDTH, HEIGHT, 7)
        rooms[3] = HomeGl.pictures(assets, "specimen/room-dark", WIDTH, HEIGHT, 5)
        empty = HomeGl.emptyVertexArray()
        loadCreature()
    }

    override fun draw(frame: SceneFrame) {
        val f = frame as SpecimenSequence.Frame
        loadCreature()
        val visible = if (f.bones != null && parts.isNotEmpty()) f.visible else 0f

        glDisable(GL_DEPTH_TEST)
        glDisable(GL_BLEND)
        glBindVertexArray(empty)
        use(room, f)
        for (i in 0..3) {
            glActiveTexture(GL_TEXTURE0 + i)
            glBindTexture(GL_TEXTURE_2D_ARRAY, rooms[i])
            glUniform1i(room[ROOM_NAMES[i]], i)
        }
        glUniform3fv(room["uu"], 1, RIGHT, 0)
        glUniform3fv(room["vw"], 1, UP, 0)
        glUniform3fv(room["ww"], 1, AHEAD, 0)
        glUniform3f(room["mp"], f.x, f.y, f.z)
        glUniform1f(room["mv"], visible)
        glUniform1f(room["zz"], LENS)
        glUniform4f(room["crop"], DOOR_X, DOOR_Y, DOOR_SIZE.toFloat(), 0f)
        glUniform2f(room["res"], WIDTH.toFloat(), HEIGHT.toFloat())
        glDrawArrays(GL_TRIANGLES, 0, 3)

        if (visible > 0)
            drawCreature(f, visible)

        glDisable(GL_DEPTH_TEST)
        glEnable(GL_BLEND)
        glBlendFunc(GL_ONE, GL_ONE)
        glBindVertexArray(empty)
        glUseProgram(dust.id)
        glUniform1f(dust["clock"], f.clock)
        glUniform1f(dust["dim"], f.dim * (1 - f.black))
        val near = ((f.z + .2f) / 1.1f).coerceIn(0f, 1f)
        glUniform1f(dust["puff"], visible * near * near * (3 - 2 * near))
        glUniform2f(dust["ctr"], .285f, .03f)
        glDrawArrays(GL_POINTS, 0, 90)
    }

    private fun use(p: Program, f: SpecimenSequence.Frame) {
        glUseProgram(p.id)
        glUniform1f(p["ap"], f.door)
        glUniform1f(p["pr"], f.ring)
        glUniform1f(p["dim"], f.dim)
        glUniform1f(p["flash"], f.flash)
        glUniform1f(p["chase"], f.chase)
        glUniform1f(p["clock"], f.clock)
        glUniform3fv(p["ro"], 1, EYE, 0)
    }

    private fun drawCreature(f: SpecimenSequence.Frame, visible: Float) {
        glEnable(GL_DEPTH_TEST)
        glDepthFunc(GL_LEQUAL)
        glClear(GL_DEPTH_BUFFER_BIT)
        glEnable(GL_BLEND)
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA)
        for (part in parts) {
            val p = part.program
            use(p, f)
            glUniform1f(p["vis"], visible)
            glUniformMatrix4fv(p["VP_"], 1, false, CAMERA, 0)
            glUniformMatrix4fv(p["B"], 5, false, f.bones, 0)
            glUniform3fv(p["U_"], 1, RIGHT, 0)
            glUniform3fv(p["V_"], 1, UP, 0)
            for ((i, t) in part.textures.withIndex()) {
                glActiveTexture(GL_TEXTURE0 + i)
                glBindTexture(GL_TEXTURE_2D, textures[t])
                glUniform1i(p["t$i"], i)
            }
            glBindVertexArray(part.vertexArray)
            if (part.blended) {
                // only its front is to be seen
                glColorMask(false, false, false, false)
                glDrawArrays(GL_TRIANGLES, 0, part.vertices)
                glColorMask(true, true, true, true)
            }
            glDrawArrays(GL_TRIANGLES, 0, part.vertices)
        }
    }

    /** On the drawing thread, once the pictures are loaded */
    private fun loadCreature() {
        val c = creature
        if (c == null || c === loaded)
            return
        loaded = c
        try {
            HomeGl.deleteTextures(textures)
            textures = IntArray(c.textures.size)
            glGenTextures(textures.size, textures, 0)
            for ((i, t) in c.textures.withIndex()) {
                glBindTexture(GL_TEXTURE_2D, textures[i])
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, t.width, t.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, t.pixels.position(0))
                glGenerateMipmap(GL_TEXTURE_2D)
            }
            parts = c.groups.map { group ->
                val m = c.materials[group.material]
                val vertices = Creature.smooth(group.vertices)
                val ids = IntArray(2)
                glGenVertexArrays(1, ids, 0)
                glGenBuffers(1, ids, 1)
                glBindVertexArray(ids[0])
                glBindBuffer(GL_ARRAY_BUFFER, ids[1])
                val data = ByteBuffer.allocateDirect(vertices.size * 4).order(ByteOrder.nativeOrder())
                data.asFloatBuffer().put(vertices)
                glBufferData(GL_ARRAY_BUFFER, data.capacity(), data, GL_STATIC_DRAW)
                var offset = 0
                for ((i, size) in ATTRIBUTES.withIndex()) {
                    glEnableVertexAttribArray(i)
                    glVertexAttribPointer(i, size, GL_FLOAT, false, Creature.SMOOTH_SIZE * 4, offset * 4)
                    offset += size
                }
                glBindVertexArray(0)
                Part(
                    Program(
                        SpecimenShaders.CREATURE_VERTEX,
                        SpecimenShaders.creatureFragment(group.material, m.glsl, m.isBlended)
                    ), ids[0], vertices.size / Creature.SMOOTH_SIZE, m.textures, m.isBlended
                )
            }.sortedBy { it.blended }
        } catch (e: IllegalStateException) {
            parts = emptyList() // the room stays empty
            Log.error("[SpecimenRenderer] creature: ${e.message}")
        }
    }

    companion object {
        const val WIDTH = 1920
        const val HEIGHT = 1080

        // The part of the room's picture that has all 91 positions of the door (design/enemy/plates.mjs)
        private const val DOOR_X = 834f
        private const val DOOR_Y = 124f
        private const val DOOR_SIZE = 800
        private val ROOM_NAMES = arrayOf("L", "U", "FL", "FU")

        /** Position, normal, four texture coordinates, weights of the bones (4 + 1) */
        private val ATTRIBUTES = intArrayOf(3, 3, 2, 2, 2, 2, 4, 1)

        // The camera the room's pictures were made with
        private const val LENS = 1.28f
        private val EYE = floatArrayOf(-1.45f, -.35f, 5.2f)
        private val AHEAD = normal(floatArrayOf(-1f - EYE[0], -.06f - EYE[1], 0f - EYE[2]))
        private val RIGHT = normal(cross(AHEAD, floatArrayOf(0f, 1f, 0f)))
        private val UP = cross(RIGHT, AHEAD)
        val CAMERA = camera()

        private fun camera(): FloatArray {
            val near = .05f
            val far = 40f
            val a = (far + near) / (far - near)
            val b = -2 * far * near / (far - near)
            val wide = LENS * 2 * HEIGHT / WIDTH
            val rows = arrayOf(
                floatArrayOf(RIGHT[0] * wide, RIGHT[1] * wide, RIGHT[2] * wide, -dot(RIGHT, EYE) * wide),
                floatArrayOf(UP[0] * LENS * 2, UP[1] * LENS * 2, UP[2] * LENS * 2, -dot(UP, EYE) * LENS * 2),
                floatArrayOf(AHEAD[0] * a, AHEAD[1] * a, AHEAD[2] * a, -dot(AHEAD, EYE) * a + b),
                floatArrayOf(AHEAD[0], AHEAD[1], AHEAD[2], -dot(AHEAD, EYE))
            )
            return FloatArray(16) { rows[it % 4][it / 4] }
        }

        private fun dot(a: FloatArray, b: FloatArray) = a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
        private fun cross(a: FloatArray, b: FloatArray) =
            floatArrayOf(a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])

        private fun normal(a: FloatArray) = sqrt(dot(a, a)).let { l -> FloatArray(3) { a[it] / l } }
    }
}
