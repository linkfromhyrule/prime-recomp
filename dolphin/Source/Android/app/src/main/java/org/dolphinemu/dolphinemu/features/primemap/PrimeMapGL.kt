// SPDX-License-Identifier: GPL-2.0-or-later
//
// PrimeHack bottom-screen map: the world layer (rooms, outlines, doors, icons, hint, Samus marker) drawn with
// OpenGL ES 3 instead of Canvas (2026-11-25). Each zone's geometry is uploaded once; per frame only the camera,
// the room/door styles and a few small dynamic pieces (icons, marker) change, so the CPU no longer projects every
// vertex. The look matches the Canvas renderer: the same outline strips (core, fringes and glow widened in screen
// pixels), door slabs, marker wedge and icon bitmaps. Screen-fixed UI stays on the Canvas view above this one.
package org.dolphinemu.dolphinemu.features.primemap

import android.content.Context
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.opengl.GLES30.*
import android.opengl.GLSurfaceView
import android.opengl.GLUtils
import android.util.Log
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.FloatBuffer
import java.nio.IntBuffer
import javax.microedition.khronos.egl.EGLConfig
import javax.microedition.khronos.opengles.GL10

/** Everything the GL layer draws in one frame. Filled on the UI thread (PrimeMapView.fillGlFrame), handed over
 *  with PrimeMapGL.submit(); the arrays are reused, so a frame is rewritten in full every time. */
class GLFrame {
    var world: MapWorld? = null
    var bg = Color.BLACK
    /** false: background only (no zone yet, or Samus's room not known). */
    var draw = false
    // Camera (OrbitCamera): position, right/up/forward axes, focal length, half viewport size, near plane.
    val cam = FloatArray(17)
    var nRooms = 0
    var rooms = IntArray(0)
    /** Per area index, 16 floats: fill, core line and glow colours (RGBA 0..1), then (half width, glow half). */
    var roomStyle = FloatArray(0)
    var sel = -1
    var selColor = 0
    /** Per door slot (MapWorld.doors), 8 floats: base rgb + k (0 = hidden), edge rgba. */
    var doorDyn = FloatArray(0)
    /** Map icons and the hint "?" (cell, screen position of the cell's ICON_CY point), at most MAX_ICONS. */
    var nIcons = 0
    val iconCell = IntArray(MAX_ICONS)
    val iconX = FloatArray(MAX_ICONS)
    val iconY = FloatArray(MAX_ICONS)
    var marker = false
    /** Edge vignette over the world layer (the Canvas renderer's RadialGradient, VIGNETTE_START/ALPHA). */
    var vignette = false
    val mk = FloatArray(21)
    /** Marker faces in draw order (MARKER_FACES): visible, colour. */
    val mkVisible = BooleanArray(6)
    val mkColor = IntArray(6)
    var mkEdge = 0

    fun ensure(nAreas: Int, nDoors: Int) {
        if (rooms.size < nAreas) rooms = IntArray(nAreas)
        if (roomStyle.size < nAreas * 16) roomStyle = FloatArray(nAreas * 16)
        if (doorDyn.size < nDoors * 8) doorDyn = FloatArray(nDoors * 8)
    }

    fun addIcon(cell: Int, x: Float, y: Float) {
        if (nIcons == MAX_ICONS) return
        iconCell[nIcons] = cell; iconX[nIcons] = x; iconY[nIcons] = y; nIcons++
    }

    companion object {
        const val MAX_ICONS = 128

        /** Icon atlas cell of a map icon kind, or -1 (not drawn). Cell ICON_HINT is the hint "?". */
        fun iconCell(k: Kind) = when (k) {
            Kind.ARROW_UP -> 0; Kind.ARROW_DOWN -> 1; Kind.SAVE -> 2; Kind.MISSILE -> 3; Kind.ELEVATOR -> 4
            Kind.TRANSLATOR -> 5; Kind.PORTAL -> 6; Kind.AMMO -> 7; Kind.MAP_STATION -> 9; Kind.LANDING -> 10
            else -> -1
        }
        const val ICON_HINT = 8
        const val ICON_CELLS = 11
        const val CELL = 96
        /** Where the icon's (x, y) sits in its cell; the hint's ring centre sits higher (its pointer hangs below). */
        const val ICON_CY = 48f
        const val HINT_CY = 36f
    }
}

class PrimeMapGL(context: Context) : GLSurfaceView(context), GLSurfaceView.Renderer {
    private val lock = Any()
    private var ui = GLFrame()
    private var pending = GLFrame()
    private var cur = GLFrame()
    private var hasPending = false

    init {
        setEGLContextClientVersion(3)
        setEGLConfigChooser(8, 8, 8, 8, 0, 0)
        preserveEGLContextOnPause = true
        setRenderer(this)
        renderMode = RENDERMODE_WHEN_DIRTY
    }

    /** The frame for the UI thread to fill; then call submit(). */
    fun frame(): GLFrame = ui

    fun submit() {
        synchronized(lock) { val t = pending; pending = ui; ui = t; hasPending = true }
        requestRender()
    }

    // ---- GL thread ----
    private var prog = 0
    private var iconProg = 0
    private var vigProg = 0
    private var vao = 0
    private var vbo = 0
    private var ibo = 0
    private var dynVao = 0
    private var dynVbo = 0
    private var iconVao = 0
    private var iconVbo = 0
    private var styleTex = 0
    private var atlasTex = 0
    private var viewW = 1
    private var viewH = 1
    private var uploaded: MapWorld? = null
    private var areaStart = IntArray(0)
    private var areaCount = IntArray(0)
    private var outlineStart = IntArray(0)
    private var outlineCount = IntArray(0)
    private var doorStart = 0
    private var doorCount = 0
    private var nDoors = 0
    private val styleBuf: FloatBuffer = direct(STYLE_W * 4 * 4).asFloatBuffer() // one row: STYLE_W RGBA32F texels
    /** One marker face: its triangle + 3 edge strips of 42 vertices, 10 floats each. */
    private val dynBuf: FloatBuffer = direct((3 + 3 * 42) * 10 * 4).asFloatBuffer()
    /** Icon quads: 6 vertices of (x, y, u, v) per icon. */
    private val iconBuf: FloatBuffer = direct(GLFrame.MAX_ICONS * 6 * 4 * 4).asFloatBuffer()
    // Uniform locations (set in onSurfaceCreated).
    private var uCam = 0; private var uR = 0; private var uU = 0; private var uF = 0; private var uFocal = 0
    private var uHalf = 0; private var uNear = 0; private var uZ = 0; private var uStyle = 0; private var uMode = 0
    private var uDynFill = 0; private var uDynLine = 0; private var uDynHalf = 0
    private var iSize = 0; private var iTex = 0
    private var vCenter = 0; private var vRadius = 0; private var vStart = 0; private var vAlpha = 0

    override fun onSurfaceCreated(gl: GL10?, config: EGLConfig?) {
        prog = program(VS, FS)
        iconProg = program(ICON_VS, ICON_FS)
        vigProg = program(VIG_VS, VIG_FS)
        fun loc(p: Int, n: String) = glGetUniformLocation(p, n)
        vCenter = loc(vigProg, "uCenter"); vRadius = loc(vigProg, "uRadius"); vStart = loc(vigProg, "uStart"); vAlpha = loc(vigProg, "uAlpha")
        uCam = loc(prog, "uCam"); uR = loc(prog, "uR"); uU = loc(prog, "uU"); uF = loc(prog, "uF"); uFocal = loc(prog, "uFocal")
        uHalf = loc(prog, "uHalf"); uNear = loc(prog, "uNear"); uZ = loc(prog, "uZ"); uStyle = loc(prog, "uStyle")
        uMode = loc(prog, "uMode"); uDynFill = loc(prog, "uDynFill"); uDynLine = loc(prog, "uDynLine"); uDynHalf = loc(prog, "uDynHalf")
        iSize = loc(iconProg, "uSize"); iTex = loc(iconProg, "uTex")
        val ids = IntArray(6)
        glGenVertexArrays(3, ids, 0); vao = ids[0]; dynVao = ids[1]; iconVao = ids[2]
        glGenBuffers(4, ids, 0); vbo = ids[0]; ibo = ids[1]; dynVbo = ids[2]; iconVbo = ids[3]
        setupWorldVao(vao, vbo); glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo)
        setupWorldVao(dynVao, dynVbo)
        glBindVertexArray(iconVao); glBindBuffer(GL_ARRAY_BUFFER, iconVbo)
        glEnableVertexAttribArray(0); glVertexAttribPointer(0, 2, GL_FLOAT, false, 16, 0)
        glEnableVertexAttribArray(1); glVertexAttribPointer(1, 2, GL_FLOAT, false, 16, 8)
        glBindVertexArray(0)
        glGenTextures(2, ids, 0); styleTex = ids[0]; atlasTex = ids[1]
        glBindTexture(GL_TEXTURE_2D, styleTex)
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST)
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST)
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, STYLE_W, 3, 0, GL_RGBA, GL_FLOAT, null)
        glBindTexture(GL_TEXTURE_2D, atlasTex)
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR)
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR)
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE)
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE)
        val atlas = Bitmap.createBitmap(GLFrame.CELL * GLFrame.ICON_CELLS, GLFrame.CELL, Bitmap.Config.ARGB_8888)
        val c = Canvas(atlas)
        val painter = IconPainter()
        for (k in Kind.values()) {
            val cell = GLFrame.iconCell(k)
            if (cell >= 0) painter.icon(c, k, cell * GLFrame.CELL + GLFrame.CELL / 2f, GLFrame.ICON_CY, ICON_R)
        }
        painter.hint(c, GLFrame.ICON_HINT * GLFrame.CELL + GLFrame.CELL / 2f, GLFrame.HINT_CY, HINT_R)
        GLUtils.texImage2D(GL_TEXTURE_2D, 0, atlas, 0) // Android bitmaps are premultiplied, as the blend expects
        atlas.recycle()
        glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE)
        glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA) // premultiplied, like Skia
        uploaded = null
    }

    override fun onSurfaceChanged(gl: GL10?, width: Int, height: Int) {
        viewW = width; viewH = height
        glViewport(0, 0, width, height)
    }

    /** Set after a failure in the GL layer: it then only clears to the background, so a map bug can never take the
     *  game down with it (an exception on the GL thread kills the whole app). */
    private var failed = false

    /** Called on the UI thread after a failure (the map switches to the Canvas renderer). */
    var onFailed: (() -> Unit)? = null

    override fun onDrawFrame(gl: GL10?) {
        synchronized(lock) { if (hasPending) { val t = cur; cur = pending; pending = t; hasPending = false } }
        if (failed) { glClearColor(0f, 0f, 0f, 1f); glClear(GL_COLOR_BUFFER_BIT); return }
        try { render(cur) } catch (e: Throwable) { // also OutOfMemoryError from a zone's buffers
            failed = true
            Log.e("PrimeMap", "GL map failed; switching to the Canvas renderer (the game keeps running)", e)
            post { onFailed?.invoke() }
        }
    }

    private fun render(f: GLFrame) {
        glClearColor(Color.red(f.bg) / 255f, Color.green(f.bg) / 255f, Color.blue(f.bg) / 255f, 1f)
        glClear(GL_COLOR_BUFFER_BIT)
        val w = f.world
        if (!f.draw || w == null) return
        if (uploaded !== w) upload(w)

        glUseProgram(prog)
        val cam = f.cam
        glUniform3f(uCam, cam[0], cam[1], cam[2])
        glUniform3f(uR, cam[3], cam[4], cam[5])
        glUniform3f(uU, cam[6], cam[7], cam[8])
        glUniform3f(uF, cam[9], cam[10], cam[11])
        glUniform1f(uFocal, cam[12])
        glUniform2f(uHalf, cam[13], cam[14])
        glUniform1f(uNear, cam[15])
        // Clip z for depths near..far (only clipping uses it: there is no depth buffer).
        val near = cam[15]; val far = 1e6f
        glUniform2f(uZ, (far + near) / (far - near), -2f * far * near / (far - near))
        glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, styleTex)
        glUniform1i(uStyle, 0)
        uploadRow(0, f.roomStyle, w.areas.size * 4)
        uploadRow(1, f.doorDyn, nDoors * 2)

        // Rooms far to near: each draw is one room's fill then its outline (as the Canvas renderer layered them).
        glUniform1i(uMode, 0)
        glBindVertexArray(vao)
        for (i in 0 until f.nRooms) {
            val a = f.rooms[i]
            if (a < areaCount.size && areaCount[a] > 0) glDrawElements(GL_TRIANGLES, areaCount[a], GL_UNSIGNED_INT, areaStart[a] * 4)
        }
        if (f.sel in outlineCount.indices && outlineCount[f.sel] > 0) {
            glUniform1i(uMode, 1)
            setColor(uDynLine, f.selColor); glUniform1f(uDynHalf, SEL_WIDTH / 2f)
            glDrawElements(GL_TRIANGLES, outlineCount[f.sel], GL_UNSIGNED_INT, outlineStart[f.sel] * 4)
            glUniform1i(uMode, 0)
        }
        if (doorCount > 0) glDrawElements(GL_TRIANGLES, doorCount, GL_UNSIGNED_INT, doorStart * 4)
        glBindVertexArray(0)

        drawIcons(f)
        if (f.marker) drawMarker(f)
        if (f.vignette) drawVignette()
    }

    /** Full-screen radial fade to black at the edges, like the Canvas RadialGradient (centre, half diagonal). */
    private fun drawVignette() {
        glUseProgram(vigProg)
        glUniform2f(vCenter, viewW / 2f, viewH / 2f)
        glUniform1f(vRadius, Math.hypot(viewW / 2.0, viewH / 2.0).toFloat())
        glUniform1f(vStart, VIGNETTE_START); glUniform1f(vAlpha, VIGNETTE_ALPHA / 255f)
        glBindVertexArray(0)
        glDrawArrays(GL_TRIANGLES, 0, 3)
    }

    private fun setColor(loc: Int, c: Int) =
        glUniform4f(loc, Color.red(c) / 255f, Color.green(c) / 255f, Color.blue(c) / 255f, Color.alpha(c) / 255f)

    private fun uploadRow(row: Int, data: FloatArray, texels: Int) {
        val n = minOf(texels, STYLE_W)
        if (n <= 0) return
        styleBuf.clear(); styleBuf.put(data, 0, n * 4); styleBuf.flip()
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, row, n, 1, GL_RGBA, GL_FLOAT, styleBuf)
    }

    private fun drawIcons(f: GLFrame) {
        if (f.nIcons == 0) return
        iconBuf.clear()
        val cell = GLFrame.CELL.toFloat()
        val atlasW = cell * GLFrame.ICON_CELLS
        for (i in 0 until f.nIcons) {
            val c = f.iconCell[i]
            val x0 = f.iconX[i] - cell / 2; val y0 = f.iconY[i] - GLFrame.ICON_CY; val x1 = x0 + cell; val y1 = y0 + cell
            val u0 = c * cell / atlasW; val u1 = (c + 1) * cell / atlasW
            corner(x0, y0, u0, 0f); corner(x1, y0, u1, 0f); corner(x1, y1, u1, 1f)
            corner(x0, y0, u0, 0f); corner(x1, y1, u1, 1f); corner(x0, y1, u0, 1f)
        }
        iconBuf.flip()
        glUseProgram(iconProg)
        glUniform2f(iSize, viewW.toFloat(), viewH.toFloat())
        glBindTexture(GL_TEXTURE_2D, atlasTex); glUniform1i(iTex, 0)
        glBindVertexArray(iconVao)
        glBindBuffer(GL_ARRAY_BUFFER, iconVbo)
        glBufferData(GL_ARRAY_BUFFER, iconBuf.limit() * 4, iconBuf, GL_STREAM_DRAW)
        glDrawArrays(GL_TRIANGLES, 0, iconBuf.limit() / 4)
        glBindVertexArray(0)
    }

    private fun corner(x: Float, y: Float, u: Float, v: Float) { iconBuf.put(x); iconBuf.put(y); iconBuf.put(u); iconBuf.put(v) }

    /** The marker wedge: each visible face, then its 1.5 px edge (as fillTri drew a filled and stroked path). */
    private fun drawMarker(f: GLFrame) {
        glUseProgram(prog) // camera uniforms are still set from the room pass
        glUniform1i(uMode, 2)
        glBindVertexArray(dynVao)
        glBindBuffer(GL_ARRAY_BUFFER, dynVbo)
        setColor(uDynLine, f.mkEdge); glUniform1f(uDynHalf, 0.75f)
        val mk = f.mk
        for (fi in 0 until 6) {
            if (!f.mkVisible[fi]) continue
            val q = MARKER_FACES[fi]
            dynBuf.clear()
            for (k in 0..2) putV(dynBuf, mk[q[k] * 3], mk[q[k] * 3 + 1], mk[q[k] * 3 + 2], 0f, 0f, 0f, 32f, 0f, 0f, 0f)
            for (k in 0..2) {
                val a = q[k]; val b = q[(k + 1) % 3]
                putLineTriangles(dynBuf, mk[a * 3], mk[a * 3 + 1], mk[a * 3 + 2], mk[b * 3], mk[b * 3 + 1], mk[b * 3 + 2])
            }
            dynBuf.flip()
            glBufferData(GL_ARRAY_BUFFER, dynBuf.limit() * 4, dynBuf, GL_STREAM_DRAW)
            setColor(uDynFill, f.mkColor[fi])
            glDrawArrays(GL_TRIANGLES, 0, dynBuf.limit() / 10)
        }
        glBindVertexArray(0)
        glUniform1i(uMode, 0)
    }

    /** One segment's strip (as putLine) as plain, unindexed triangles (kind 5, marker edge): 42 vertices. */
    private fun putLineTriangles(b: FloatBuffer, ax: Float, ay: Float, az: Float, bx: Float, by: Float, bz: Float) {
        for (k in 0 until 7) {
            // (end, offset) of the quad's corners: (0,k) (0,k+1) (1,k+1), (0,k) (1,k+1) (1,k)
            for ((e, o) in QUAD) putV(b, ax, ay, az, bx, by, bz, 40f + k + o, e.toFloat(), 0f, 0f)
        }
    }

    // ---- static geometry of one zone ----
    private fun upload(w: MapWorld) {
        val t0 = System.nanoTime()
        var nv = 0; var ni = 0
        for (a in w.areas) { nv += a.vx.size + a.segs.size / 2 * 16; ni += a.tris.size + a.segs.size / 2 * 42 }
        val doors = w.doors
        nDoors = minOf(doors.size, MAX_DOORS)
        nv += nDoors * (24 + 24 * 16); ni += nDoors * (36 + 24 * 42)
        val vb = direct(nv * 40).asFloatBuffer()
        val ib = direct(ni * 4).asIntBuffer()
        areaStart = IntArray(w.areas.size); areaCount = IntArray(w.areas.size)
        outlineStart = IntArray(w.areas.size); outlineCount = IntArray(w.areas.size)
        var v = 0
        for (a in w.areas) {
            val id = a.index.toFloat()
            areaStart[a.index] = ib.position()
            for (i in a.vx.indices) putV(vb, a.vx[i], a.vy[i], a.vz[i], 0f, 0f, 0f, 0f, 0f, 0f, id)
            for (t in a.tris) ib.put(v + t)
            v += a.vx.size
            outlineStart[a.index] = ib.position()
            var s = 0
            while (s < a.segs.size) {
                val p = a.segs[s]; val q = a.segs[s + 1]
                v = putLine(vb, ib, v, a.vx[p], a.vy[p], a.vz[p], a.vx[q], a.vy[q], a.vz[q], 8f, 0f, id)
                s += 2
            }
            outlineCount[a.index] = ib.position() - outlineStart[a.index]
            areaCount[a.index] = ib.position() - areaStart[a.index]
        }
        doorStart = ib.position()
        val stat = FloatArray(STYLE_W * 4)
        for (s in 0 until nDoors) {
            val m = w.objects[doors[s]].xf
            val o = s * 16
            stat[o] = m[3]; stat[o + 1] = m[7]; stat[o + 2] = m[11]
            for (ax in 0..2) {
                val e = DOOR_EXT[ax]
                stat[o + 4 + ax * 4] = m[ax] * e; stat[o + 5 + ax * 4] = m[4 + ax] * e; stat[o + 6 + ax * 4] = m[8 + ax] * e
            }
            val sf = s.toFloat()
            for (f in 0 until 6) {
                val q = DOOR_FACES[f]
                for (k in 0..3) putV(vb, sx(q[k]), sy(q[k]), sz(q[k]), 0f, 0f, 0f, 16f, 0f, f.toFloat(), sf)
                ib.put(v); ib.put(v + 1); ib.put(v + 2); ib.put(v); ib.put(v + 2); ib.put(v + 3)
                v += 4
            }
            for (f in 0 until 6) {
                val q = DOOR_FACES[f]
                for (k in 0..3) {
                    val a = q[k]; val b = q[(k + 1) % 4]
                    v = putLine(vb, ib, v, sx(a), sy(a), sz(a), sx(b), sy(b), sz(b), 24f, f.toFloat(), sf)
                }
            }
        }
        doorCount = ib.position() - doorStart
        vb.flip(); ib.flip()
        glBindBuffer(GL_ARRAY_BUFFER, vbo)
        glBufferData(GL_ARRAY_BUFFER, vb.limit() * 4, vb, GL_STATIC_DRAW)
        glBindVertexArray(vao)
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo)
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, ib.limit() * 4, ib, GL_STATIC_DRAW)
        glBindVertexArray(0)
        glBindTexture(GL_TEXTURE_2D, styleTex)
        styleBuf.clear(); styleBuf.put(stat); styleBuf.flip()
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 2, STYLE_W, 1, GL_RGBA, GL_FLOAT, styleBuf)
        uploaded = w
        Log.i("PrimeMap", "GL zone %08x: %d vertices, %d indices, %d doors, %.1f ms".format(
            w.id, v, doorStart + doorCount, nDoors, (System.nanoTime() - t0) / 1e6))
    }

    /** One segment's strip: 16 vertices (end 0/1 x 8 offsets across) and 7 quads; kindBase 8 = room outline,
     *  24 = door edge. Returns the next vertex index. */
    private fun putLine(vb: FloatBuffer, ib: IntBuffer, v: Int, ax: Float, ay: Float, az: Float,
                        bx: Float, by: Float, bz: Float, kindBase: Float, face: Float, id: Float): Int {
        for (e in 0..1) for (o in 0..7) putV(vb, ax, ay, az, bx, by, bz, kindBase + o, e.toFloat(), face, id)
        for (k in 0 until 7) {
            val a = v + k; val e = v + 8 + k
            ib.put(a); ib.put(a + 1); ib.put(e + 1); ib.put(a); ib.put(e + 1); ib.put(e)
        }
        return v + 16
    }

    private fun putV(b: FloatBuffer, ax: Float, ay: Float, az: Float, bx: Float, by: Float, bz: Float,
                     kindOff: Float, end: Float, face: Float, id: Float) {
        b.put(ax); b.put(ay); b.put(az); b.put(bx); b.put(by); b.put(bz); b.put(kindOff); b.put(end); b.put(face); b.put(id)
    }

    private fun setupWorldVao(vao: Int, buf: Int) {
        glBindVertexArray(vao); glBindBuffer(GL_ARRAY_BUFFER, buf)
        glEnableVertexAttribArray(0); glVertexAttribPointer(0, 3, GL_FLOAT, false, 40, 0)
        glEnableVertexAttribArray(1); glVertexAttribPointer(1, 3, GL_FLOAT, false, 40, 12)
        glEnableVertexAttribArray(2); glVertexAttribPointer(2, 4, GL_FLOAT, false, 40, 24)
        glBindVertexArray(0)
    }

    private fun program(vs: String, fs: String): Int {
        fun shader(type: Int, src: String): Int {
            val s = glCreateShader(type); glShaderSource(s, src); glCompileShader(s)
            val ok = IntArray(1); glGetShaderiv(s, GL_COMPILE_STATUS, ok, 0)
            if (ok[0] == 0) Log.e("PrimeMap", "GL shader: " + glGetShaderInfoLog(s))
            return s
        }
        val p = glCreateProgram()
        glAttachShader(p, shader(GL_VERTEX_SHADER, vs)); glAttachShader(p, shader(GL_FRAGMENT_SHADER, fs))
        glLinkProgram(p)
        val ok = IntArray(1); glGetProgramiv(p, GL_LINK_STATUS, ok, 0)
        if (ok[0] == 0) Log.e("PrimeMap", "GL link: " + glGetProgramInfoLog(p))
        return p
    }

    companion object {
        const val STYLE_W = 2048
        const val MAX_DOORS = 512
        const val ICON_R = 20f
        const val HINT_R = 22f
        // Corner i of a slab (DOOR_FACES): bit 2 = +X, bit 1 = +Y, bit 0 = +Z.
        private fun sx(i: Int) = if (i and 4 != 0) 1f else -1f
        private fun sy(i: Int) = if (i and 2 != 0) 1f else -1f
        private fun sz(i: Int) = if (i and 1 != 0) 1f else -1f
        /** (end, +offset) of the 6 corners of strip quad k: (0,k) (0,k+1) (1,k+1), (0,k) (1,k+1) (1,k). */
        private val QUAD = arrayOf(0 to 0, 0 to 1, 1 to 1, 0 to 0, 1 to 1, 1 to 0)

        private fun direct(bytes: Int): ByteBuffer = ByteBuffer.allocateDirect(bytes).order(ByteOrder.nativeOrder())

        // aP = (kind * 8 + offset index, end 0/1, door face, room area index or door slot)
        // kinds: 0 room fill, 1 room outline, 2 door face, 3 door edge, 4 marker face, 5 marker edge
        private const val VS = """#version 300 es
precision highp float;
precision highp int;
layout(location = 0) in vec3 aA;
layout(location = 1) in vec3 aB;
layout(location = 2) in vec4 aP;
uniform vec3 uCam; uniform vec3 uR; uniform vec3 uU; uniform vec3 uF;
uniform float uFocal; uniform vec2 uHalf; uniform float uNear; uniform vec2 uZ;
uniform highp sampler2D uStyle;
uniform int uMode;   // 0 zone geometry, 1 selected room outline, 2 marker
uniform vec4 uDynFill; uniform vec4 uDynLine; uniform float uDynHalf;
out vec4 vColor;
const float FE = 0.8;   // FRINGE
const vec4 HIDE = vec4(2.0, 2.0, 2.0, 1.0);

vec4 clipOf(vec3 p) {
    vec3 q = p - uCam;
    float d = dot(q, uF);
    return vec4(dot(q, uR) * uFocal / uHalf.x, dot(q, uU) * uFocal / uHalf.y, d * uZ.x + uZ.y, d);
}
vec4 tex(int x, int y) { return texelFetch(uStyle, ivec2(x, y), 0); }
vec4 premul(vec4 c) { return vec4(c.rgb * c.a, c.a); }
void hide() { gl_Position = HIDE; vColor = vec4(0.0); }

// A thick line strip vertex: offsets across -g-fe, -g, -h-fe, -h, h, h+fe, g, g+fe (core 2h, fringes fe, glow 2g),
// lengthened past each end by h (core) or g (glow), widened in screen pixels like drawThickLines.
void line(vec3 A, vec3 B, float end, int off, float h, float g, vec4 core, vec4 glow) {
    vec4 ca = clipOf(A); vec4 cb = clipOf(B);
    if (ca.w <= uNear || cb.w <= uNear) { hide(); return; }
    vec2 sa = ca.xy / ca.w * uHalf; vec2 sb = cb.xy / cb.w * uHalf;
    vec2 d = sb - sa; float len = length(d);
    d = len < 1e-3 ? vec2(1.0, 0.0) : d / len;
    vec2 n = vec2(-d.y, d.x);
    float o; float cap; vec4 col;
    if (off == 0) { o = -g - FE; cap = g; col = vec4(glow.rgb, 0.0); }
    else if (off == 1) { o = -g; cap = g; col = glow; }
    else if (off == 2) { o = -h - FE; cap = h; col = glow; }
    else if (off == 3) { o = -h; cap = h; col = core; }
    else if (off == 4) { o = h; cap = h; col = core; }
    else if (off == 5) { o = h + FE; cap = h; col = glow; }
    else if (off == 6) { o = g; cap = g; col = glow; }
    else { o = g + FE; cap = g; col = vec4(glow.rgb, 0.0); }
    vec2 s = (end < 0.5 ? sa - d * cap : sb + d * cap) + n * o;
    vec4 c = end < 0.5 ? ca : cb;
    gl_Position = vec4(s / uHalf * c.w, c.z, c.w);
    vColor = premul(col);
}
// A line without glow: the glow offsets collapse onto the fringe and stay transparent.
void plainLine(vec3 A, vec3 B, float end, int off, float h, vec4 c) { line(A, B, end, off, h, h + FE, c, vec4(c.rgb, 0.0)); }

vec3 doorPoint(int id, vec3 s, float k) {
    vec4 c = tex(id * 4, 2);
    return c.xyz + k * (s.x * tex(id * 4 + 1, 2).xyz + s.y * tex(id * 4 + 2, 2).xyz + s.z * tex(id * 4 + 3, 2).xyz);
}
bool doorFace(int id, int f, float k) {
    int ax = f / 2; float sgn = (f - ax * 2) == 0 ? -1.0 : 1.0;
    vec3 axis = tex(id * 4 + 1 + ax, 2).xyz;
    vec3 p = tex(id * 4, 2).xyz + sgn * k * axis;
    return dot(sgn * axis, uCam - p) > 0.0;
}

void main() {
    int ko = int(aP.x + 0.5); int kind = ko / 8; int off = ko - kind * 8;
    float end = aP.y; int face = int(aP.z + 0.5); int id = int(aP.w + 0.5);
    if (kind == 0) {
        if (uMode == 1) { hide(); return; }
        gl_Position = clipOf(aA); vColor = premul(tex(id * 4, 0));
    } else if (kind == 1) {
        if (uMode == 1) plainLine(aA, aB, end, off, uDynHalf, uDynLine);
        else { vec4 s = tex(id * 4 + 3, 0); line(aA, aB, end, off, s.x, s.y, tex(id * 4 + 1, 0), tex(id * 4 + 2, 0)); }
    } else if (kind == 2 || kind == 3) {
        vec4 dyn = tex(id * 2, 1);
        float k = dyn.a;
        if (k <= 0.0 || !doorFace(id, face, k)) { hide(); return; }
        if (kind == 2) {
            float sh = face < 2 ? 1.0 : face < 4 ? 0.75 : face == 4 ? 0.55 : 1.25; // DOOR_SHADE
            gl_Position = clipOf(doorPoint(id, aA, k));
            vColor = vec4(clamp(dyn.rgb * sh, 0.0, 1.0), 1.0);
        } else {
            plainLine(doorPoint(id, aA, k), doorPoint(id, aB, k), end, off, 0.6, tex(id * 2 + 1, 1));
        }
    } else if (kind == 4) {
        gl_Position = clipOf(aA); vColor = premul(uDynFill);
    } else {
        plainLine(aA, aB, end, off, uDynHalf, uDynLine);
    }
}
"""
        private const val FS = """#version 300 es
precision mediump float;
in vec4 vColor;
out vec4 o;
void main() { o = vColor; }
"""
        // One triangle covering the screen (vertex ids 0..2), no buffers.
        private const val VIG_VS = """#version 300 es
void main() {
    vec2 p = vec2(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0);
    gl_Position = vec4(p, 0.0, 1.0);
}
"""
        private const val VIG_FS = """#version 300 es
precision highp float;
uniform vec2 uCenter; uniform float uRadius; uniform float uStart; uniform float uAlpha;
out vec4 o;
void main() {
    float r = length(gl_FragCoord.xy - uCenter) / uRadius;
    float a = uAlpha * clamp((r - uStart) / (1.0 - uStart), 0.0, 1.0);
    o = vec4(0.0, 0.0, 0.0, a); // premultiplied black
}
"""
        private const val ICON_VS = """#version 300 es
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUv;
uniform vec2 uSize;
out vec2 vUv;
void main() { gl_Position = vec4(aPos.x / uSize.x * 2.0 - 1.0, 1.0 - aPos.y / uSize.y * 2.0, 0.0, 1.0); vUv = aUv; }
"""
        private const val ICON_FS = """#version 300 es
precision mediump float;
uniform sampler2D uTex;
in vec2 vUv;
out vec4 o;
void main() { o = texture(uTex, vUv); }
"""
    }
}
