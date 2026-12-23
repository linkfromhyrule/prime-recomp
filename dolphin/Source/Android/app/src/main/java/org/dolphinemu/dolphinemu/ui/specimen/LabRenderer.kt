// SPDX-License-Identifier: GPL-2.0-or-later

package org.dolphinemu.dolphinemu.ui.specimen

import android.content.res.AssetManager
import android.opengl.GLES30.*
import org.dolphinemu.dolphinemu.ui.specimen.HomeGl.Program
import org.dolphinemu.dolphinemu.ui.specimen.LabSequence.Kind
import org.dolphinemu.dolphinemu.utils.Log
import kotlin.math.sin

/**
 * Prime Recomp: draws the Field lab screen: the room, its four creatures with a shadow map and their reflection on the floor, the
 * tank, the cannon's glow. Measured on the AYN Thor before it was built (notes/2026-12-08-b1-redesigns.md): 3.6 ms per picture.
 */
class LabRenderer(private val assets: AssetManager) : SceneRenderer {
    /** (equal: the same three creatures) */
    private data class Wanted(val pirate: Creature?, val parasite: Creature?, val metroid: Creature?)

    @Volatile
    private var wanted = Wanted(null, null, null)

    /** Any thread */
    fun setCreatures(pirate: Creature?, parasite: Creature?, metroid: Creature?) {
        wanted = Wanted(pirate, parasite, metroid)
    }

    private class Model(val parts: List<HomeGl.Part>, val textures: IntArray, val depth: Program) {
        fun delete() {
            parts.forEach { it.delete() }
            HomeGl.deleteTextures(textures)
            depth.delete()
        }
    }

    private var loaded: Wanted? = null
    private var models = emptyMap<Kind, Model>()

    private lateinit var room: Program
    private lateinit var glass: Program
    private lateinit var glow: Program
    private lateinit var mote: Program
    private var rooms = IntArray(0)
    private var empty = 0
    private var shadowTexture = 0
    private var shadowFrame = 0

    override fun load() {
        room = Program(LabShaders.FULL_VERTEX, LabShaders.ROOM_FRAGMENT)
        glass = Program(LabShaders.FULL_VERTEX, LabShaders.GLASS_FRAGMENT)
        glow = Program(LabShaders.GLOW_VERTEX, LabShaders.GLOW_FRAGMENT)
        mote = Program(LabShaders.MOTE_VERTEX, LabShaders.MOTE_FRAGMENT)
        rooms = intArrayOf(
            HomeGl.pictures(assets, "lab/door", DOOR_SIZE, DOOR_SIZE, 91),
            HomeGl.pictures(assets, "lab/room", HomeRenderer.WIDTH, HomeRenderer.HEIGHT, 7),
            HomeGl.pictures(assets, "lab/lamps", HomeRenderer.WIDTH, HomeRenderer.HEIGHT, 3)
        )
        empty = HomeGl.emptyVertexArray()

        val ids = IntArray(1)
        glGenTextures(1, ids, 0)
        shadowTexture = ids[0]
        glBindTexture(GL_TEXTURE_2D, shadowTexture)
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_DEPTH_COMPONENT24, SHADOW_SIZE, SHADOW_SIZE)
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR)
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR)
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE)
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE)
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE)
        glGenFramebuffers(1, ids, 0)
        shadowFrame = ids[0]
        glBindFramebuffer(GL_FRAMEBUFFER, shadowFrame)
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, shadowTexture, 0)
        glDrawBuffers(1, intArrayOf(GL_NONE), 0)
        val complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE
        glBindFramebuffer(GL_FRAMEBUFFER, 0)
        check(complete) { "shadow map" }
        loadCreatures()
    }

    override fun forget() {
        rooms = IntArray(0)
        loaded = null
        models = emptyMap()
        shadowTexture = 0
        shadowFrame = 0
    }

    override fun release() {
        HomeGl.deleteTextures(rooms)
        dropCreatures()
        if (::room.isInitialized) room.delete()
        if (::glass.isInitialized) glass.delete()
        if (::glow.isInitialized) glow.delete()
        if (::mote.isInitialized) mote.delete()
        glDeleteVertexArrays(1, intArrayOf(empty), 0)
        glDeleteTextures(1, intArrayOf(shadowTexture), 0)
        glDeleteFramebuffers(1, intArrayOf(shadowFrame), 0)
        forget()
    }

    private fun dropCreatures() {
        models.values.forEach { it.delete() }
        models = emptyMap()
    }

    private fun loadCreatures() {
        val w = wanted
        if (w == loaded)
            return
        loaded = w
        dropCreatures()
        val all = listOf(Kind.PIRATE to w.pirate, Kind.PARASITE to w.parasite, Kind.METROID to w.metroid)
        if (all.any { it.second == null })
            return
        val made = HashMap<Kind, Model>()
        try {
            for ((kind, c) in all)
                made[kind] = model(c!!)
            models = made
        } catch (e: IllegalStateException) {
            made.values.forEach { it.delete() } // (those made before the one that failed)
            dropCreatures() // the room stays empty
            Log.error("[LabRenderer] creatures: ${e.message}")
        }
    }

    /** Throws IllegalStateException, having given back what it made */
    private fun model(c: Creature): Model {
        val textures = HomeGl.textures(c)
        val vertex = LabShaders.creatureVertex(c.rest.size)
        val parts = ArrayList<HomeGl.Part>()
        try {
            for (group in c.groups) {
                val m = c.materials[group.material]
                parts += HomeGl.part(
                    Skeleton.rounder(group.vertices), ATTRIBUTES, Program(vertex, LabShaders.creatureFragment(group.material, m)), m
                )
            }
            return Model(parts.sortedBy { it.material.isBlended }, textures, Program(vertex, LabShaders.DEPTH_FRAGMENT))
        } catch (e: IllegalStateException) {
            parts.forEach { it.delete() }
            HomeGl.deleteTextures(textures)
            throw e
        }
    }

    private fun common(p: Program, f: LabSequence.Frame) {
        glUseProgram(p.id)
        glUniform1f(p["ap"], f.door)
        glUniform1f(p["pr"], f.ring)
        glUniform1f(p["lamp"], f.lamp)
        glUniform1f(p["dim"], f.dim)
        glUniform1f(p["flash"], f.flash)
        glUniform1f(p["clock"], f.clock)
        glUniform1f(p["gun"], f.gun)
        glUniform1f(p["burst"], f.burst)
        HomeGl.uniform(p, "ro", CAMERA.eye)
        glUniform3fv(p["muz"], 1, f.muzzle, 0)
        glUniformMatrix4fv(p["SM_"], 1, false, SHADOW_VIEW, 0)
        glUniform1i(p["SH"], 8)
    }

    private fun camera(p: Program) {
        HomeGl.uniform(p, "uu", CAMERA.right)
        HomeGl.uniform(p, "vw", CAMERA.up)
        HomeGl.uniform(p, "ww", CAMERA.ahead)
        glUniform1f(p["zz"], CAMERA.lens.toFloat())
        glUniform2f(p["res"], HomeRenderer.WIDTH.toFloat(), HomeRenderer.HEIGHT.toFloat())
    }

    override fun draw(frame: SceneFrame) {
        val f = frame as LabSequence.Frame
        loadCreatures()
        val bodies = if (models.size == 3) f.bodies else emptyList()

        // shadow map of the key lamp
        glActiveTexture(GL_TEXTURE8)
        glBindTexture(GL_TEXTURE_2D, 0)
        glBindFramebuffer(GL_FRAMEBUFFER, shadowFrame)
        glViewport(0, 0, SHADOW_SIZE, SHADOW_SIZE)
        glDisable(GL_BLEND)
        glEnable(GL_DEPTH_TEST)
        glDepthFunc(GL_LEQUAL)
        glDepthMask(true)
        glClear(GL_DEPTH_BUFFER_BIT)
        for (b in bodies) {
            if (b.inTank) continue
            val model = models.getValue(b.kind)
            val p = model.depth
            glUseProgram(p.id)
            glUniformMatrix4fv(p["VP_"], 1, false, SHADOW_VIEW, 0)
            glUniformMatrix4fv(p["G"], 1, false, b.place, 0)
            glUniform4fv(p["B"], b.bones.size / 4, b.bones, 0)
            for (part in model.parts) {
                if (part.material.isAdded) continue
                glBindVertexArray(part.vertexArray)
                glDrawArrays(GL_TRIANGLES, 0, part.vertices)
            }
        }
        glBindFramebuffer(GL_FRAMEBUFFER, 0)
        glActiveTexture(GL_TEXTURE8)
        glBindTexture(GL_TEXTURE_2D, shadowTexture)

        glViewport(0, 0, HomeRenderer.WIDTH, HomeRenderer.HEIGHT)
        glDisable(GL_DEPTH_TEST)
        glBindVertexArray(empty)
        common(room, f)
        camera(room)
        HomeGl.bind(room, rooms, ROOM_NAMES)
        glUniform4f(room["crop"], DOOR_X, DOOR_Y, DOOR_SIZE.toFloat(), 0f)
        glUniform4fv(room["feet"], 5, if (bodies.isEmpty()) NO_FEET else f.feet, 0)
        glDrawArrays(GL_TRIANGLES, 0, 3)

        glEnable(GL_BLEND)
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA)
        glEnable(GL_DEPTH_TEST)
        glClear(GL_DEPTH_BUFFER_BIT)
        for (b in bodies) if (!b.inTank) drawBody(f, b, true)
        glClear(GL_DEPTH_BUFFER_BIT)
        for (b in bodies) if (b.inTank) drawBody(f, b, false)

        glDisable(GL_DEPTH_TEST)
        glBindVertexArray(empty)
        common(glass, f)
        camera(glass)
        glDrawArrays(GL_TRIANGLES, 0, 3)

        glEnable(GL_DEPTH_TEST)
        glClear(GL_DEPTH_BUFFER_BIT)
        for (b in bodies) if (!b.inTank) drawBody(f, b, false)

        glDisable(GL_DEPTH_TEST)
        glBlendFunc(GL_ONE, GL_ONE)
        glBindVertexArray(empty)
        if (f.gun > 0) {
            glUseProgram(glow.id)
            glUniform2f(glow["at"], f.whiteX / 480 - 1, 1 - f.whiteY / 270)
            val j = .94f + .06f * sin(f.clock * 47)
            glUniform1f(glow["size"], (.3f * f.gun + 2.6f * f.burst) * j)
            val k = .9f * f.gun + 1.5f * f.burst
            glUniform3f(glow["col"], k, .34f * k, .1f * k)
            glUniform1f(glow["star"], .35f * f.gun * f.gun * f.gun + f.burst)
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4)
        }
        glUseProgram(mote.id)
        glUniform1f(mote["clock"], f.clock)
        glUniform1f(mote["dim"], f.dim * (.4f + .6f * f.lamp))
        glDrawArrays(GL_POINTS, 0, 90)
    }

    /** mirrored: its reflection on the floor */
    private fun drawBody(f: LabSequence.Frame, b: LabSequence.Body, mirrored: Boolean) {
        val model = models.getValue(b.kind)
        for (part in model.parts) {
            val m = part.material
            if (mirrored && m.isBlended) continue
            val p = part.program
            common(p, f)
            glUniform1f(p["vis"], 1f)
            glUniform1f(p["intank"], if (b.inTank) 1f else 0f)
            glUniform1f(p["mir"], if (mirrored) 1f else 0f)
            glUniformMatrix4fv(p["VP_"], 1, false, VIEW, 0)
            glUniformMatrix4fv(p["G"], 1, false, b.place, 0)
            glUniform4fv(p["B"], b.bones.size / 4, b.bones, 0)
            HomeGl.uniform(p, "U_", CAMERA.right)
            HomeGl.uniform(p, "V_", CAMERA.up)
            HomeGl.bind(p, IntArray(m.textures.size) { model.textures[m.textures[it]] }, SkywardRenderer.SAMPLERS, GL_TEXTURE_2D)
            glBindVertexArray(part.vertexArray)
            if ((m.isBlended && !m.isAdded) || mirrored) {
                glColorMask(false, false, false, false)
                glDrawArrays(GL_TRIANGLES, 0, part.vertices)
                glColorMask(true, true, true, true)
            }
            if (m.isAdded) glDepthMask(false)
            glDrawArrays(GL_TRIANGLES, 0, part.vertices)
            glDepthMask(true)
        }
    }

    companion object {
        // The part of the picture that has all 91 positions of the door (design/enemy/plates5.mjs)
        private const val DOOR_X = 745f
        private const val DOOR_Y = 115f
        private const val DOOR_SIZE = 800
        private val ROOM_NAMES = arrayOf("L", "FL", "X")
        private const val SHADOW_SIZE = 1024
        private val NO_FEET = FloatArray(20)

        /** Position, normal, four texture coordinates, four weights, four bones */
        private val ATTRIBUTES = intArrayOf(3, 3, 2, 2, 2, 2, 4, 4)

        private val CAMERA = LabSequence.CAMERA
        private val VIEW = CAMERA.matrix(HomeRenderer.WIDTH.toDouble() / HomeRenderer.HEIGHT, .2, 40.0)
        private val SHADOW_VIEW = shadowView()

        private fun shadowView(): FloatArray {
            val lamp = LabSequence.LAMP
            val a = SceneCamera.normal(DoubleArray(3) { doubleArrayOf(-.15, -1.1, 1.15)[it] - lamp[it] })
            val b = SceneCamera.normal(SceneCamera.cross(a, doubleArrayOf(.0, 1.0, .0)))
            return SceneCamera.view(lamp, b, SceneCamera.cross(b, a), a, 1.15, 1.15, .5, 7.0)
        }
    }
}
