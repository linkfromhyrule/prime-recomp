// SPDX-License-Identifier: GPL-2.0-or-later
//
// Thor-style button prompts for Metroid Prime Trilogy (R3M), drawn on the device (a port of the author's PC script).
//
// Sources (installed by the player, not shipped): Terg500's "Metroid Prime Trilogy HD Interface" pack (a top-level
// folder under Load/Textures/R3M whose name contains "Interface") and jvook's "PrimeHack Controller Button Icons"
// (a folder whose name contains "Controller"). For every prompt texture the game uses, the Wii button is replaced:
// - lettered prompts are redrawn as a gamepad button (circle, stick, trigger, bumper, pill or D-pad arm) with the
//   label of the button the player mapped, in the place of the interface pack's glyph;
// - jvook's Nunchuk panel and "Z + stick" combos keep his art with the key part repainted;
// - jvook's stick, mask and motion art is copied as is.
// Game textures are stored upside down: everything is drawn upright and flipped before saving.
package org.dolphinemu.dolphinemu.features.primemap

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.BlurMaskFilter
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.LinearGradient
import android.graphics.Matrix
import android.graphics.Paint
import android.graphics.Path
import android.graphics.PorterDuff
import android.graphics.PorterDuffXfermode
import android.graphics.Rect
import android.graphics.RectF
import android.graphics.Shader
import android.graphics.Typeface
import android.util.Log
import java.io.ByteArrayOutputStream
import java.io.File
import kotlin.math.abs
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt

object PromptMaker {
    /** Bump when the drawing changes, so existing prompt folders are redrawn. */
    const val VERSION = 1

    /** Default label per variant group (the shipped mapping), used when a group's mapping has no plain label. */
    val DEFAULTS = mapOf("A" to "R2", "B" to "B", "C" to "A", "Z" to "L2", "MINUS" to "L3", "PLUS" to "R1",
        "ONE" to "SELECT", "TWO" to "START", "DDOWN" to "X")

    private class Entry(val group: String, val hl: Boolean = false, val black: Boolean = false,
                        val combo: Boolean = false, val panel: Boolean = false)

    /** Texture hash -> what it shows. */
    private val TABLE = HashMap<String, Entry>().apply {
        fun tag(group: String, hashes: String, hl: Boolean = false, black: Boolean = false,
                combo: Boolean = false, panel: Boolean = false) {
            for (h in hashes.split(' ')) put(h, Entry(group, hl, black, combo, panel))
        }
        tag("A", "173f3a24d9dd4a66 1b7367b593278835 2a304e0fc49a883c 47002754133e4ff5 54e294522955b32e b0c321687c7a410b f00e0e837140250a")
        tag("A", "380a4ed102753a91 db014c47357a98a2", hl = true)
        tag("A", "4eb90bb511d2b10e", black = true)
        tag("B", "43be3d9c0c2e2dbd 5945fd1a085a2aeb ce9f9d8116478553 f0599000a4f68a36")
        tag("B", "f2e2eeb12e0e82c0", hl = true)
        tag("B", "10ca6dca25531ce9", black = true)
        tag("C", "52bc65cd8d4b0905 a7ef87b56d6b4bdf dbcb14f0171b30d3")
        tag("Z", "5fa30f82f962b236 8a3e8ec9d97c84f7 e74dc87e7b4eef8d")
        tag("MINUS", "889e80824c922249 9af2d52683113ecc a28e2885c4fe7e1c")
        tag("MINUS", "701e7c156583abfc", hl = true)
        tag("PLUS", "7e31a38b70ecbddd 96342171475066ab b4f4fb242799c981 c3af34349deab463")
        tag("PLUS", "bb3467a83b7dad05", hl = true)
        tag("ONE", "86475f276fb14e06 877ac67dc3c23f97 4f0ad2e2995bddb5 af76096726fc1854")
        tag("ONE", "b7bcef92f3f7378d", hl = true)
        tag("TWO", "2d9b5d2d0a406a63 cb44bdce7a961a9d dfe44df2c8105710 f26190a488d42e7c")
        tag("DDOWN", "975e1a31b02a2a68 e81f99c205eb24d0 40eb94b9a870f61e 47dc2607b727f563 4bb466582c2d7aff 5f9d31eed71b7733 63eacd0666203c96 b0a79df2f424260e b6ee0b617b179b2c ec8bc72a0c6b2b7d")
        tag("Z", "05ace719b52918bb", panel = true)
        tag("Z", "40ea01bf6f2aceae", panel = true, hl = true)
        tag("Z", "23cf53ad89c9fd1b 59808344c616ced7 6ac1c1da82026c89 70ff98b99f564308 75914a5d05565cd7 7fbc4a84faef18ee 86d6d4197093f397 93dd5118ba11a908 a05f9156a9b8da71", combo = true)
    }

    /** jvook's stick, mask and motion art: copied unchanged so it wins over the interface pack. */
    private val KEEP = ("0064d1faaf79a1de 0749accc3ceb7f65 0d85d548a5776b9c 1606dfde024ac097 16a58a4eea792bbe " +
        "175a89d65955dc3b 1bf2957bffda8c54 27dedcf777de34c0 360b0a27d8d03e02 3ee19d4f14128a9b 41703e382ee91ba1 " +
        "42ca5ae71fc5a4dd 4c3b4cc767632866 54905731a04b6c37 569c97647cd0e0c9 62ae16454d4083a4 6cf2ab7d53aae895 " +
        "6cfc7cc23de5c69b 70a90df632629730 7500eac8a6381a8b 7a518177afff0bc2 835ed629d0fed238 92a58bc7eb71f53d " +
        "970859e57fe24761 97f0f0097895b8cd 9fb461fb5a0c4962 a60e7e0eac9a75e7 a77dca3e506142a9 bf0e66339a12f23a " +
        "bf152ef2b7f5c2fd bfdffec3c8943aea c5fa21384e2e25f7 cf4f74a2ee89bdbe d3576576ea854c06 e65a03d74465035d " +
        "f09993aa62c3a11b f181b6e30ad22338 f3f27c5e92f56472 f5cdd86ad2b9b9c3 f86841b072527b52 ffeb4d8af2d792d8")
        .split(' ').toSet()

    /** Every texture hash the prompts use. */
    private val WANTED = TABLE.keys + KEEP

    /** Label -> button shape; its keys are the labels the drawing knows (PromptSync's INPUTS map to these). */
    private val SHAPE = mapOf("A" to "circle", "B" to "circle", "X" to "circle", "Y" to "circle",
        "L3" to "stick", "R3" to "stick", "L2" to "trigger", "R2" to "trigger", "L1" to "bumper", "R1" to "bumper",
        "SELECT" to "pill", "START" to "pill", "UP" to "dpad", "DOWN" to "dpad", "LEFT" to "dpad", "RIGHT" to "dpad")

    private val FACE_TOP = Color.rgb(250, 250, 250)
    private val FACE_BOT = Color.rgb(196, 198, 204)
    private val EDGE = Color.rgb(120, 122, 130)
    private val INK = Color.rgb(60, 62, 70)
    private val ORANGE = Color.rgb(255, 140, 20)
    private val STICK_RING = Color.rgb(170, 172, 180)
    private val BOLD: Typeface = Typeface.create("sans-serif", Typeface.BOLD)
    private val NARROW: Typeface = Typeface.create("sans-serif-condensed", Typeface.BOLD)

    /** Source files by texture hash. */
    class Sources(val iface: Map<String, File>, val jvook: Map<String, File>) {
        val usable get() = iface.keys.any { it in TABLE } || jvook.keys.any { it in TABLE }

        /** A fingerprint of the source files (names, sizes, times): a change means "draw again". */
        fun fingerprint(): String {
            var h = 17L
            for (f in (iface.values + jvook.values).sortedBy { it.path }) {
                h = h * 31 + f.path.hashCode(); h = h * 31 + f.length(); h = h * 31 + f.lastModified()
            }
            return "%d/%d/%x".format(iface.size, jvook.size, h)
        }
    }

    private fun hashOf(name: String): String? = name.removeSuffix(".png").split('_').let { if (it.size >= 3) it[it.size - 2] else null }

    /** Finds the two packs' prompt textures among the top-level folders of `r3m` (all but `skip`). */
    fun findSources(r3m: File, skip: File): Sources {
        val iface = HashMap<String, File>()
        val jv = HashMap<String, File>()
        for (dir in r3m.listFiles().orEmpty().sortedBy { it.name }) {
            if (!dir.isDirectory || dir == skip) continue
            val target = when {
                dir.name.contains("Interface", ignoreCase = true) -> iface
                dir.name.contains("Controller", ignoreCase = true) -> jv
                else -> continue
            }
            dir.walkTopDown().filter { it.isFile && it.name.startsWith("tex1_") && it.name.endsWith(".png") }
                .forEach { f -> hashOf(f.name)?.takeIf { it in WANTED }?.let { target.putIfAbsent(it, f) } }
        }
        return Sources(iface, jv)
    }

    /** Files written, and prompts that could not be drawn. */
    class Made(val written: Int, val failed: Int)

    /** Draws every prompt for `labels` (group -> label) into `out`, rewriting only files whose bytes change and
     *  removing files that no longer belong there. */
    fun make(src: Sources, labels: Map<String, String>, out: File): Made {
        out.mkdirs()
        var written = 0
        var failed = 0
        val keep = HashSet<String>()
        /** Writes `bytes` as `name` unless the file already holds them. */
        fun put(name: String, bytes: ByteArray) {
            keep += name
            val dst = File(out, name)
            if (dst.length() == bytes.size.toLong() && dst.readBytes().contentEquals(bytes)) return
            dst.writeBytes(bytes) // in place: Dolphin's texture watcher reloads on modify
            written++
        }
        for (h in WANTED.sorted()) {
            val ifaceFile = src.iface[h]
            val jvFile = src.jvook[h]
            val name = (ifaceFile ?: jvFile)?.name ?: continue
            if (h in KEEP) {
                if (jvFile != null) put(name, jvFile.readBytes())
                continue
            }
            val e = TABLE.getValue(h)
            val label = labels[e.group]?.takeIf { it in SHAPE } ?: DEFAULTS.getValue(e.group)
            val bmp = try {
                render(name, e, label, ifaceFile, jvFile)
            } catch (ex: Throwable) { // incl. OutOfMemoryError on a huge source image
                Log.w(PromptSync.TAG, "prompt $name not drawn", ex); failed++; null
            } ?: continue
            put(name, ByteArrayOutputStream().also { bmp.compress(Bitmap.CompressFormat.PNG, 100, it) }.toByteArray())
            bmp.recycle()
        }
        for (f in out.listFiles().orEmpty()) {
            if (f.isFile && f.name.endsWith(".png") && f.name !in keep) f.delete()
        }
        return Made(written, failed)
    }

    // ---- Drawing ----

    private fun load(f: File): Bitmap? = BitmapFactory.decodeFile(f.path,
        BitmapFactory.Options().apply { inPreferredConfig = Bitmap.Config.ARGB_8888; inMutable = true; inScaled = false })

    /** A mutable, vertically flipped copy of `b`; `b` is recycled. */
    private fun flipped(b: Bitmap): Bitmap {
        val t = Bitmap.createBitmap(b, 0, 0, b.width, b.height, Matrix().apply { preScale(1f, -1f) }, false)
        val out = t.copy(Bitmap.Config.ARGB_8888, true)
        if (t !== b) t.recycle()
        b.recycle()
        return out
    }

    private fun pixels(b: Bitmap): IntArray = IntArray(b.width * b.height).also { b.getPixels(it, 0, b.width, 0, 0, b.width, b.height) }

    private fun shadowPaint(lw: Float) = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.argb(110, 0, 0, 0); maskFilter = BlurMaskFilter(max(0.5f, lw * 1.7f), BlurMaskFilter.Blur.NORMAL)
    }

    private fun render(name: String, e: Entry, label: String, ifaceFile: File?, jvFile: File?): Bitmap? {
        if (e.combo || e.panel) {
            val base = flipped(load(jvFile ?: return null) ?: return null)
            val w = base.width; val h = base.height
            val c = Canvas(base)
            val clear = Paint().apply { xfermode = PorterDuffXfermode(PorterDuff.Mode.CLEAR) }
            val px = pixels(base)
            if (e.combo) {
                // The left component (the Z key) spans from the first non-empty column to the next empty one.
                fun colMax(x: Int): Int { var m = 0; for (y in 0 until h) m = max(m, Color.alpha(px[y * w + x])); return m }
                var x = 0
                while (x < w && colMax(x) < 20) x++
                val start = x
                while (x < w && colMax(x) >= 20) x++
                val end = x
                c.drawRect(start.toFloat(), 0f, (end + 1).toFloat(), (h + 1).toFloat(), clear)
                drawButton(c, label, start.toFloat(), 0f, (end - start).toFloat(), h.toFloat(), false)
            } else {
                // Navy panel with the Z key in the middle: the key = bright grey pixels away from the blue border.
                var kx0 = Int.MAX_VALUE; var ky0 = Int.MAX_VALUE; var kx1 = -1; var ky1 = -1
                for (yy in 0 until h) for (xx in (w * 0.1).toInt() until (w * 0.9).toInt()) {
                    val p = px[yy * w + xx]
                    if (Color.alpha(p) > 200 && abs(Color.red(p) - Color.blue(p)) < 12 && Color.red(p) > 50) {
                        kx0 = min(kx0, xx); ky0 = min(ky0, yy); kx1 = max(kx1, xx); ky1 = max(ky1, yy)
                    }
                }
                if (kx1 < 0) return null
                val pad = 6
                val bg = px[(ky0 + ky1) / 2 * w + (w * 0.2).toInt()]
                c.drawRect((kx0 - pad).toFloat(), (ky0 - pad).toFloat(), (kx1 + pad + 1).toFloat(), (ky1 + pad + 1).toFloat(),
                    Paint().apply { color = bg; xfermode = PorterDuffXfermode(PorterDuff.Mode.SRC) })
                val side = ((kx1 - kx0 + 2 * pad) * 1.15).toInt()
                val cx = (kx0 + kx1) / 2; val cy = (ky0 + ky1) / 2
                drawButton(c, label, (cx - side / 2).toFloat(), (cy - side / 2).toFloat(), side.toFloat(), side.toFloat(), e.hl)
            }
            return flipped(base)
        }
        // Lettered prompt: a button the size of the original glyph, on a canvas 4x the game texture.
        val orig = load(ifaceFile ?: jvFile ?: return null) ?: return null
        val size = name.split('_')[1].split('x')
        val cw = size[0].toInt() * 4; val ch = size[1].toInt() * 4
        val bb = glyphBox(flipped(orig), cw, ch) ?: return null // (glyphBox recycles the flipped copy)
        val bw = bb.width(); val bh = bb.height()
        val side = min(max(bw, bh), min(cw, ch))
        val cx = (bb.left + bb.right) / 2; val cy = (bb.top + bb.bottom) / 2
        val bx0 = min(max(0, cx - side / 2), cw - side)
        val by0 = min(max(0, cy - side / 2), ch - side)
        val canvas = Bitmap.createBitmap(cw, ch, Bitmap.Config.ARGB_8888)
        if (e.black) canvas.eraseColor(Color.BLACK)
        drawButton(Canvas(canvas), label, bx0.toFloat(), by0.toFloat(), side.toFloat(), side.toFloat(), e.hl)
        return flipped(canvas)
    }

    /** Bounding box of the original glyph (upright image, recycled), scaled to cw x ch. Opaque images: non-black pixels. */
    private fun glyphBox(up: Bitmap, cw: Int, ch: Int): Rect? {
        val w = up.width; val h = up.height
        val px = pixels(up)
        up.recycle()
        val opaque = Color.alpha(px[(h - 1) * w]) == 255 // (0,0) of the stored, upside-down image
        var x0 = Int.MAX_VALUE; var y0 = Int.MAX_VALUE; var x1 = -1; var y1 = -1
        for (y in 0 until h) for (x in 0 until w) {
            val p = px[y * w + x]
            val on = if (opaque) {
                (Color.red(p) * 299 + Color.green(p) * 587 + Color.blue(p) * 114) / 1000 > 30
            } else Color.alpha(p) > 40
            if (on) { x0 = min(x0, x); y0 = min(y0, y); x1 = max(x1, x); y1 = max(y1, y) }
        }
        if (x1 < 0) return null
        val sx = cw.toFloat() / w; val sy = ch.toFloat() / h
        return Rect((x0 * sx).toInt(), (y0 * sy).toInt(), ((x1 + 1) * sx).roundToInt(), ((y1 + 1) * sy).roundToInt())
    }

    /** An upright gamepad button with `label`, filling the box (x, y, w, h) with margins. */
    private fun drawButton(c: Canvas, label: String, x: Float, y: Float, w: Float, h: Float, hl: Boolean) {
        val shape = SHAPE.getValue(label)
        if (shape == "dpad") { drawDpad(c, label, x, y, w, h, hl); return }
        val m = min(w, h) * 0.06f
        val box: RectF
        var radius: Float
        if (shape == "circle" || shape == "stick") {
            val d = min(w, h) - 2 * m
            box = RectF(x + (w - d) / 2, y + (h - d) / 2, x + (w + d) / 2, y + (h + d) / 2)
            radius = d / 2
        } else {
            val bw = w - 2 * m
            val bh = min(bw * when (shape) { "trigger" -> 0.74f; "bumper" -> 0.62f; else -> 0.52f }, h - 2 * m)
            box = RectF(x + (w - bw) / 2, y + (h - bh) / 2, x + (w + bw) / 2, y + (h + bh) / 2)
            radius = when (shape) { "pill" -> bh / 2; "trigger" -> bh * 0.38f; else -> bh * 0.32f }
        }
        val bw = box.width(); val bh = box.height()
        val lw = max(0.5f, min(bw, bh) * 0.07f)
        // Drop shadow, body (vertical gradient), outline, stick ring, label.
        c.drawRoundRect(RectF(box.left, box.top + lw, box.right, box.bottom + lw), radius, radius, shadowPaint(lw))
        c.drawRoundRect(box, radius, radius, Paint(Paint.ANTI_ALIAS_FLAG).apply {
            shader = LinearGradient(0f, box.top, 0f, box.bottom, FACE_TOP, FACE_BOT, Shader.TileMode.CLAMP)
        })
        val ew = if (hl) lw * 2 else lw
        val inset = RectF(box).apply { inset(ew / 2, ew / 2) }
        c.drawRoundRect(inset, max(0f, radius - ew / 2), max(0f, radius - ew / 2), Paint(Paint.ANTI_ALIAS_FLAG).apply {
            style = Paint.Style.STROKE; strokeWidth = ew; color = if (hl) ORANGE else EDGE
        })
        if (shape == "stick") {
            val i = bw * 0.16f + lw / 2
            c.drawOval(RectF(box.left + i, box.top + i, box.right - i, box.bottom - i), Paint(Paint.ANTI_ALIAS_FLAG).apply {
                style = Paint.Style.STROKE; strokeWidth = lw; color = STICK_RING
            })
        }
        val padX = bw * when (shape) { "circle" -> 0.30f; "stick" -> 0.22f; "pill" -> 0.07f; else -> 0.10f }
        val padY = bh * (if (shape == "circle" || shape == "stick") 0.24f else 0.15f)
        val text = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = INK; typeface = if (shape == "pill") NARROW else BOLD }
        val r = Rect()
        var size = bh - 2 * padY
        while (size > 1f) {
            text.textSize = size
            text.getTextBounds(label, 0, label.length, r)
            if (r.width() <= bw - 2 * padX && r.height() <= bh - 2 * padY) break
            size -= 0.25f
        }
        c.drawText(label, box.left + (bw - r.width()) / 2 - r.left, box.top + (bh - r.height()) / 2 - r.top, text)
    }

    /** D-pad cross with a dark arrow on the pressed arm. */
    private fun drawDpad(c: Canvas, label: String, x: Float, y: Float, w: Float, h: Float, hl: Boolean) {
        val d = min(w, h) - 2 * min(w, h) * 0.06f
        val cx = x + w / 2; val cy = y + h / 2
        val t = d * 0.36f
        val lw = max(0.5f, d * 0.05f)
        val ew = if (hl) lw * 2 else lw
        val r = t * 0.22f
        val arms = listOf(RectF(cx - t / 2, cy - d / 2, cx + t / 2, cy + d / 2), RectF(cx - d / 2, cy - t / 2, cx + d / 2, cy + t / 2))
        val cross = Path().apply { for (a in arms) addRoundRect(RectF(a.left, a.top + lw, a.right, a.bottom + lw), r, r, Path.Direction.CW) }
        c.drawPath(cross, shadowPaint(lw))
        val edge = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = if (hl) ORANGE else EDGE }
        for (a in arms) c.drawRoundRect(a, r, r, edge)
        fun armFace(a: RectF) = Path().apply { addRoundRect(RectF(a).apply { inset(ew, ew) }, max(1f, r - ew), max(1f, r - ew), Path.Direction.CW) }
        val face = Path().apply { op(armFace(arms[0]), armFace(arms[1]), Path.Op.UNION) }
        c.drawPath(face, Paint(Paint.ANTI_ALIAS_FLAG).apply {
            shader = LinearGradient(0f, y, 0f, y + h, FACE_TOP, FACE_BOT, Shader.TileMode.CLAMP)
        })
        // Arrow on the pressed arm: tip k from the centre, length n, half-width b.
        val k = d / 2 - t * 0.18f; val n = t * 0.72f; val b = t * 0.36f
        val (dx, dy) = when (label) { "UP" -> 0f to -1f; "DOWN" -> 0f to 1f; "LEFT" -> -1f to 0f; else -> 1f to 0f }
        val bx = cx + dx * (k - n); val by = cy + dy * (k - n)
        c.drawPath(Path().apply {
            moveTo(cx + dx * k, cy + dy * k); lineTo(bx - dy * b, by - dx * b); lineTo(bx + dy * b, by + dx * b); close()
        }, Paint(Paint.ANTI_ALIAS_FLAG).apply { color = INK })
    }
}
