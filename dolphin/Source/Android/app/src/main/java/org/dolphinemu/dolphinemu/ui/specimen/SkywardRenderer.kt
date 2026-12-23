// SPDX-License-Identifier: GPL-2.0-or-later

package org.dolphinemu.dolphinemu.ui.specimen

import android.content.res.AssetManager
import android.opengl.GLES30.*
import org.dolphinemu.dolphinemu.ui.specimen.HomeGl.Program
import org.dolphinemu.dolphinemu.utils.Log

/**
 * Prime Recomp: draws the Skyward screen's gate and Ridley. Measured on the AYN Thor before it was built
 * (notes/2026-12-08-b1-redesigns.md): 1.5 ms per picture.
 */
class SkywardRenderer(private val assets: AssetManager) : SceneRenderer {
    /** Set from any thread */
    @Volatile
    var creature: Creature? = null

    private lateinit var room: Program
    private lateinit var mote: Program
    private var rooms = IntArray(0)
    private var empty = 0
    private var loaded: Creature? = null
    private var parts = emptyList<HomeGl.Part>()
    private var textures = IntArray(0)

    override fun load() {
        room = Program(SkywardShaders.ROOM_VERTEX, SkywardShaders.ROOM_FRAGMENT)
        mote = Program(SkywardShaders.MOTE_VERTEX, SkywardShaders.MOTE_FRAGMENT)
        rooms = intArrayOf(
            HomeGl.pictures(assets, "skyward/door-lit", DOOR_SIZE, DOOR_SIZE, 91),
            HomeGl.pictures(assets, "skyward/door-dark", DOOR_SIZE, DOOR_SIZE, 1),
            HomeGl.pictures(assets, "skyward/room-lit", HomeRenderer.WIDTH, HomeRenderer.HEIGHT, 7),
            HomeGl.pictures(assets, "skyward/room-dark", HomeRenderer.WIDTH, HomeRenderer.HEIGHT, 1)
        )
        empty = HomeGl.emptyVertexArray()
        loadCreature()
    }

    override fun forget() {
        rooms = IntArray(0)
        loaded = null
        parts = emptyList()
        textures = IntArray(0)
    }

    override fun release() {
        HomeGl.deleteTextures(rooms)
        dropCreature()
        if (::room.isInitialized) room.delete()
        if (::mote.isInitialized) mote.delete()
        glDeleteVertexArrays(1, intArrayOf(empty), 0)
        forget()
    }

    private fun dropCreature() {
        HomeGl.deleteTextures(textures)
        parts.forEach { it.delete() }
        parts = emptyList()
        textures = IntArray(0)
    }

    private fun loadCreature() {
        val c = creature
        if (c == null || c === loaded)
            return
        loaded = c
        dropCreature()
        val made = ArrayList<HomeGl.Part>()
        try {
            textures = HomeGl.textures(c)
            val vertex = SkywardShaders.creatureVertex(c.rest.size)
            for (group in c.groups) {
                val m = c.materials[group.material]
                made += HomeGl.part(
                    Skeleton.finer(group.vertices), ATTRIBUTES, Program(vertex, SkywardShaders.creatureFragment(group.material, m)), m
                )
            }
            parts = made.sortedBy { it.material.isBlended }
        } catch (e: IllegalStateException) {
            made.forEach { it.delete() } // (the parts made before the one that failed)
            dropCreature() // the sky stays empty
            Log.error("[SkywardRenderer] creature: ${e.message}")
        }
    }

    private fun common(p: Program, f: SkywardSequence.Frame) {
        glUseProgram(p.id)
        glUniform1f(p["ap"], f.door)
        glUniform1f(p["pr"], f.ring)
        glUniform1f(p["dim"], f.dim)
        glUniform1f(p["flash"], f.flash)
        glUniform1f(p["clock"], f.clock)
        HomeGl.uniform(p, "ro", CAMERA.eye)
    }

    override fun draw(frame: SceneFrame) {
        val f = frame as SkywardSequence.Frame
        loadCreature()
        glDisable(GL_DEPTH_TEST)
        glDisable(GL_BLEND)
        glBindVertexArray(empty)
        common(room, f)
        HomeGl.bind(room, rooms, ROOM_NAMES)
        HomeGl.uniform(room, "uu", CAMERA.right)
        HomeGl.uniform(room, "vw", CAMERA.up)
        HomeGl.uniform(room, "ww", CAMERA.ahead)
        glUniform1f(room["zz"], CAMERA.lens.toFloat())
        glUniform1f(room["shade"], f.shade)
        glUniform4f(room["crop"], DOOR_X, DOOR_Y, DOOR_SIZE.toFloat(), 0f)
        glUniform2f(room["res"], HomeRenderer.WIDTH.toFloat(), HomeRenderer.HEIGHT.toFloat())
        glDrawArrays(GL_TRIANGLES, 0, 3)

        if (parts.isNotEmpty()) {
            for (r in f.flights) {
                glEnable(GL_DEPTH_TEST)
                glClear(GL_DEPTH_BUFFER_BIT)
                glDepthFunc(GL_LEQUAL)
                glEnable(GL_BLEND)
                glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA)
                for (part in parts) {
                    val p = part.program
                    common(p, f)
                    glUniform1f(p["vis"], r.visible)
                    glUniformMatrix4fv(p["VP_"], 1, false, VIEW, 0)
                    glUniformMatrix4fv(p["G"], 1, false, r.place, 0)
                    glUniform4fv(p["B"], r.bones.size / 4, r.bones, 0)
                    HomeGl.uniform(p, "U_", CAMERA.right)
                    HomeGl.uniform(p, "V_", CAMERA.up)
                    HomeGl.bind(p, IntArray(part.material.textures.size) { textures[part.material.textures[it]] }, SAMPLERS, GL_TEXTURE_2D)
                    glBindVertexArray(part.vertexArray)
                    if (part.material.isBlended) {
                        // only the wing's front is to be seen
                        glColorMask(false, false, false, false)
                        glDrawArrays(GL_TRIANGLES, 0, part.vertices)
                        glColorMask(true, true, true, true)
                    }
                    glDrawArrays(GL_TRIANGLES, 0, part.vertices)
                }
            }
        }

        glDisable(GL_DEPTH_TEST)
        glEnable(GL_BLEND)
        glBlendFunc(GL_ONE, GL_ONE)
        glBindVertexArray(empty)
        glUseProgram(mote.id)
        glUniform1f(mote["clock"], f.clock)
        glUniform1f(mote["dim"], f.dim)
        glDrawArrays(GL_POINTS, 0, 80)
    }

    companion object {
        // The part of the picture that has all 91 positions of the gate (design/enemy/plates4.mjs)
        private const val DOOR_X = 864f
        private const val DOOR_Y = 144f
        private const val DOOR_SIZE = 800
        private val ROOM_NAMES = arrayOf("L", "U", "FL", "FU")
        val SAMPLERS = Array(8) { "t$it" }

        /** Position, normal, four texture coordinates, bone 1, bone 2, weight of bone 1 */
        private val ATTRIBUTES = intArrayOf(3, 3, 2, 2, 2, 2, 3)

        private val CAMERA = SkywardSequence.CAMERA
        private val VIEW = CAMERA.matrix(HomeRenderer.WIDTH.toDouble() / HomeRenderer.HEIGHT, .05, 80.0)
    }
}
