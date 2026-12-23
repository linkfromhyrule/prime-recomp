// SPDX-License-Identifier: GPL-2.0-or-later

package org.dolphinemu.dolphinemu.ui.specimen

import android.content.res.AssetManager
import android.opengl.EGL14
import android.opengl.GLES30.*
import android.opengl.GLSurfaceView
import org.dolphinemu.dolphinemu.utils.Log
import java.io.IOException
import javax.microedition.khronos.egl.EGLConfig
import javax.microedition.khronos.opengles.GL10

/**
 * Prime Recomp: draws the start screen's picture at [WIDTH] x [HEIGHT], in the design that is showing. Only that one's pictures are
 * in memory (about 150 MB each).
 */
class HomeRenderer(
    private val assets: AssetManager, private val onReady: () -> Unit,
    /** A design could not be loaded or drawn; on the drawing thread */
    private val onFailed: (HomeDesign) -> Unit
) : GLSurfaceView.Renderer {
    /** What to draw next; set from any thread. A frame of another design than [design] is not drawn */
    @Volatile
    var frame: SceneFrame? = null

    private val specimen = SpecimenRenderer(assets)
    private val skyward = SkywardRenderer(assets)
    private val lab = LabRenderer(assets)

    /** The design to draw; changed with [prepare] */
    private var design: HomeDesign? = null
    private var loaded: HomeDesign? = null
    private var failed = false

    private fun of(d: HomeDesign): SceneRenderer = when (d) {
        HomeDesign.SPECIMEN -> specimen
        HomeDesign.SKYWARD -> skyward
        HomeDesign.FIELD_LAB -> lab
    }

    /** Set from any thread, also after the surface is there; each design takes what it needs */
    fun setCreatures(creatures: Map<String, Creature>) {
        specimen.creature = creatures["metroid"]
        skyward.creature = creatures["ridley"]
        lab.setCreatures(creatures["pirate"], creatures["parasite"], creatures["metroid"])
    }

    /** On the drawing thread (GLSurfaceView.queueEvent): loads the design's pictures and gives back the other's */
    fun prepare(d: HomeDesign) {
        design = d
        load()
    }

    private fun load() {
        val d = design ?: return
        // (no context: the app was left just now; it comes with the next picture)
        if (loaded == d || EGL14.eglGetCurrentContext() == EGL14.EGL_NO_CONTEXT)
            return
        loaded?.let { of(it).release() }
        loaded = null
        failed = false
        try {
            of(d).load()
            loaded = d
        } catch (e: IllegalStateException) {
            fail(e)
        } catch (e: IOException) {
            fail(e)
        }
    }

    /** The interface is usable without the picture */
    private fun fail(e: Exception) {
        failed = true
        Log.error("[HomeRenderer] $design: ${e.message}")
        try {
            design?.let { of(it).release() }
        } catch (_: RuntimeException) {
            // (it was not all there)
        }
        design?.let(onFailed)
    }

    override fun onSurfaceCreated(gl: GL10?, config: EGLConfig?) {
        // (a new context: what was loaded into an earlier one is gone)
        loaded?.let { of(it).forget() }
        loaded = null
        load()
        onReady()
    }

    override fun onSurfaceChanged(gl: GL10?, width: Int, height: Int) = glViewport(0, 0, width, height)

    override fun onDrawFrame(gl: GL10?) {
        if (loaded != design && !failed)
            load()
        val d = design
        val f = frame
        val fits = when (d) {
            HomeDesign.SPECIMEN -> f is SpecimenSequence.Frame
            HomeDesign.SKYWARD -> f is SkywardSequence.Frame
            HomeDesign.FIELD_LAB -> f is LabSequence.Frame
            null -> false
        }
        if (failed || loaded != d || d == null || f == null || !fits) {
            glClearColor(0f, 0f, 0f, 1f)
            glClear(GL_COLOR_BUFFER_BIT)
            return
        }
        try {
            of(d).draw(f)
        } catch (e: IllegalStateException) {
            fail(e) // (a creature's shader)
        }
    }

    companion object {
        const val WIDTH = 1920
        const val HEIGHT = 1080
    }
}
