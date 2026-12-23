// SPDX-License-Identifier: GPL-2.0-or-later

package org.dolphinemu.dolphinemu.ui.specimen

import android.content.res.AssetManager
import android.opengl.GLES30.*
import java.io.DataInputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder

/** Prime Recomp: draws one design of the start screen, on the drawing thread of [HomeRenderer] */
interface SceneRenderer {
    /** Programs and the room's pictures; throws IllegalStateException or IOException */
    fun load()

    /** Gives back what [load] and the creatures took */
    fun release()

    /** The context is gone, and with it everything that was in it */
    fun forget()

    /** frame: of this design's sequence */
    fun draw(frame: SceneFrame)
}

/** Prime Recomp: what the renderers of the start screen share */
object HomeGl {
    class Program(vertex: String, fragment: String) {
        val id = glCreateProgram()
        private val places = HashMap<String, Int>()

        init {
            try {
                for ((type, source) in listOf(GL_VERTEX_SHADER to vertex, GL_FRAGMENT_SHADER to fragment)) {
                    val shader = glCreateShader(type)
                    glShaderSource(shader, source)
                    glCompileShader(shader)
                    val ok = IntArray(1)
                    glGetShaderiv(shader, GL_COMPILE_STATUS, ok, 0)
                    val log = if (ok[0] != 0) "" else glGetShaderInfoLog(shader)
                    if (ok[0] != 0)
                        glAttachShader(id, shader)
                    glDeleteShader(shader)
                    check(ok[0] != 0) { "shader: $log" }
                }
                glLinkProgram(id)
                val ok = IntArray(1)
                glGetProgramiv(id, GL_LINK_STATUS, ok, 0)
                check(ok[0] != 0) { "program: " + glGetProgramInfoLog(id) }
            } catch (e: IllegalStateException) {
                glDeleteProgram(id) // (no one else knows it)
                throw e
            }
        }

        operator fun get(name: String) = places.getOrPut(name) { glGetUniformLocation(id, name) }

        fun delete() = glDeleteProgram(id)
    }

    /** A part of a creature: one material's triangles */
    class Part(
        val program: Program, val vertexArray: Int, val buffer: Int, val vertices: Int, val material: Creature.Material
    ) {
        fun delete() {
            program.delete()
            glDeleteVertexArrays(1, intArrayOf(vertexArray), 0)
            glDeleteBuffers(1, intArrayOf(buffer), 0)
        }
    }

    /** A creature's pictures, with mipmaps */
    fun textures(c: Creature): IntArray {
        val ids = IntArray(c.textures.size)
        glGenTextures(ids.size, ids, 0)
        for ((i, t) in c.textures.withIndex()) {
            glBindTexture(GL_TEXTURE_2D, ids[i])
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, t.width, t.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, t.pixels.position(0))
            glGenerateMipmap(GL_TEXTURE_2D)
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR)
        }
        return ids
    }

    /** Vertices of floats as a vertex array: attribute i has sizes[i] numbers */
    fun part(vertices: FloatArray, sizes: IntArray, program: Program, material: Creature.Material): Part {
        val stride = sizes.sum()
        val ids = IntArray(2)
        glGenVertexArrays(1, ids, 0)
        glGenBuffers(1, ids, 1)
        glBindVertexArray(ids[0])
        glBindBuffer(GL_ARRAY_BUFFER, ids[1])
        val data = ByteBuffer.allocateDirect(vertices.size * 4).order(ByteOrder.nativeOrder())
        data.asFloatBuffer().put(vertices)
        glBufferData(GL_ARRAY_BUFFER, data.capacity(), data, GL_STATIC_DRAW)
        var offset = 0
        for ((i, size) in sizes.withIndex()) {
            glEnableVertexAttribArray(i)
            glVertexAttribPointer(i, size, GL_FLOAT, false, stride * 4, offset * 4)
            offset += size
        }
        glBindVertexArray(0)
        return Part(program, ids[0], ids[1], vertices.size / stride, material)
    }

    /** ETC2 pictures from the app's assets, one after the other in one file, as a texture array */
    fun pictures(assets: AssetManager, name: String, width: Int, height: Int, count: Int): Int {
        val texture = IntArray(1).also { glGenTextures(1, it, 0) }[0]
        glBindTexture(GL_TEXTURE_2D_ARRAY, texture)
        glTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, GL_COMPRESSED_RGB8_ETC2, width, height, count)
        val bytes = ByteArray(width * height / 2)
        val buffer = ByteBuffer.allocateDirect(bytes.size)
        DataInputStream(assets.open("$name.etc").buffered(1 shl 18)).use {
            for (i in 0 until count) {
                it.readFully(bytes)
                buffer.position(0)
                buffer.put(bytes).position(0)
                glCompressedTexSubImage3D(
                    GL_TEXTURE_2D_ARRAY, 0, 0, 0, i, width, height, 1, GL_COMPRESSED_RGB8_ETC2, bytes.size, buffer
                )
            }
        }
        for (filter in listOf(GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER))
            glTexParameteri(GL_TEXTURE_2D_ARRAY, filter, GL_LINEAR)
        for (wrap in listOf(GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T))
            glTexParameteri(GL_TEXTURE_2D_ARRAY, wrap, GL_CLAMP_TO_EDGE)
        return texture
    }

    fun emptyVertexArray() = IntArray(1).also { glGenVertexArrays(1, it, 0) }[0]

    fun deleteTextures(ids: IntArray) {
        if (ids.isNotEmpty())
            glDeleteTextures(ids.size, ids, 0)
    }

    fun bind(p: Program, textures: IntArray, names: Array<String>, target: Int = GL_TEXTURE_2D_ARRAY) {
        for ((i, t) in textures.withIndex()) {
            glActiveTexture(GL_TEXTURE0 + i)
            glBindTexture(target, t)
            glUniform1i(p[names[i]], i)
        }
    }

    fun uniform(p: Program, name: String, v: DoubleArray) = glUniform3f(p[name], v[0].toFloat(), v[1].toFloat(), v[2].toFloat())
}
