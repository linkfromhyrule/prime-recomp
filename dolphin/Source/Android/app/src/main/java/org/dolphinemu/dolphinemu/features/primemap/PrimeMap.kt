// SPDX-License-Identifier: GPL-2.0-or-later
// PrimeHack Android: live 3D area map for Metroid Prime on a second (bottom) display, e.g. AYN Thor.
// Map geometry comes from the player's own Metroid Prime Trilogy disc: on first use the core builds
// <user dir>/PrimeMap/mp1|mp2|mp3/<mlvl>.json (Core/PrimeHack/MapDataExtract; ensureMapData below). The folder the
// world id is found in decides the game.

package org.dolphinemu.dolphinemu.features.primemap

import android.app.Activity
import android.app.Presentation
import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.DashPathEffect
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RectF
import android.graphics.Typeface
import android.hardware.display.DisplayManager
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.util.Log
import android.view.Choreographer
import android.view.Display
import android.view.GestureDetector
import android.view.Gravity
import android.view.HapticFeedbackConstants
import android.view.MotionEvent
import android.view.ScaleGestureDetector
import android.view.View
import android.view.WindowManager
import android.widget.FrameLayout
import androidx.core.graphics.ColorUtils
import org.dolphinemu.dolphinemu.BuildConfig
import org.dolphinemu.dolphinemu.NativeLibrary
import org.dolphinemu.dolphinemu.activities.EmulationActivity
import org.dolphinemu.dolphinemu.utils.DirectoryInitialization
import org.json.JSONObject
import java.io.File
import kotlin.concurrent.thread
import kotlin.math.abs
import kotlin.math.atan2
import kotlin.math.cos
import kotlin.math.exp
import kotlin.math.hypot
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToLong
import kotlin.math.sin
import kotlin.math.sqrt
import kotlin.math.tan

private const val TAG = "PrimeMap"
private const val WAITING = "Waiting for game..."
private val OPENED_DOOR = Color.rgb(60, 200, 50)
/** Beam doors need their beam every time, so they keep their colour after being opened (Prime 2: user,
 *  2026-11-24; Prime 1 Wave/Ice/Plasma likewise, 2026-11-25). */
private val BEAM_DOORS = setOf(Kind.DOOR_PURPLE, Kind.DOOR_WHITE, Kind.DOOR_RED,
    Kind.DOOR_DARK, Kind.DOOR_LIGHT, Kind.DOOR_ANNIHILATOR)

/** One colour theme for the whole panel (map, HUD chips, rings, Samus marker).
 *  Map fills are ARGB: their alpha is the opacity at full strength. Door colours stay the game's. */
data class MapTheme(
    val id: String, val label: String,
    val bg: Int,
    val curA: Int, val curB: Int, val curLine: Int, // current room pulses curA <-> curB
    val expFill: Int, val expLine: Int,             // explored rooms
    val mapFill: Int, val mapLine: Int,             // map-station-only rooms
    val selected: Int,                              // tapped room outline + label
    val accent: Int, val accentInk: Int,            // active toggles / current beam+visor, ink on them
    val text: Int, val dim: Int,
    val panel: Int, val edge: Int,                  // opaque chip / ring ground and its border
    val owned: Int, val ownedInk: Int,              // owned (not current) ring wedge outline + ink
    val locked: Int, val lockedIcon: Int,           // not-found wedge dashes + lock
    val energyNum: Int, val energyBar: Int, val energyTrack: Int, val missile: Int, val powerBomb: Int,
    val marker: Int, val markerTip: Int,            // Samus wedge body + tip (shape stays the in-game one)
    val typeface: Typeface
)

object Themes {
    private val condensed: Typeface = Typeface.create("sans-serif-condensed", Typeface.BOLD)
    private val medium: Typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)

    /** Mockup C: cyan hologram (classic green/red Samus marker). */
    val CYAN = MapTheme("cyan", "Cyan",
        bg = Color.rgb(4, 18, 26),
        curA = Color.argb(120, 160, 225, 240), curB = Color.argb(175, 216, 251, 255), curLine = Color.WHITE,
        expFill = Color.argb(60, 24, 182, 214), expLine = Color.rgb(87, 227, 255),
        mapFill = Color.argb(30, 42, 109, 134), mapLine = Color.argb(210, 61, 135, 163),
        selected = Color.rgb(255, 209, 102),
        accent = Color.rgb(87, 227, 255), accentInk = Color.rgb(230, 251, 255),
        text = Color.rgb(201, 246, 255), dim = Color.rgb(111, 184, 204),
        panel = Color.rgb(4, 18, 26), edge = Color.rgb(31, 90, 110),
        owned = Color.rgb(47, 127, 150), ownedInk = Color.rgb(127, 217, 238),
        locked = Color.rgb(31, 70, 86), lockedIcon = Color.rgb(47, 97, 117),
        energyNum = Color.rgb(255, 209, 102), energyBar = Color.rgb(87, 227, 255), energyTrack = Color.rgb(15, 50, 64),
        missile = Color.rgb(255, 155, 61), powerBomb = Color.rgb(255, 209, 102),
        marker = Color.rgb(90, 200, 60), markerTip = Color.rgb(235, 50, 35),
        typeface = condensed)

    /** Mockup C1: Phazon violet structure, teal for you and anything active. */
    val PHAZON = MapTheme("phazon", "Phazon",
        bg = Color.rgb(12, 10, 26),
        curA = Color.argb(150, 180, 165, 255), curB = Color.argb(205, 244, 233, 255), curLine = Color.WHITE,
        expFill = Color.argb(107, 91, 63, 214), expLine = Color.rgb(157, 134, 255),
        mapFill = Color.argb(56, 58, 53, 96), mapLine = Color.argb(210, 106, 99, 148),
        selected = Color.rgb(56, 242, 199),
        accent = Color.rgb(56, 242, 199), accentInk = Color.rgb(201, 255, 241),
        text = Color.rgb(236, 232, 255), dim = Color.rgb(160, 152, 204),
        panel = Color.rgb(12, 10, 26), edge = Color.rgb(43, 38, 80),
        owned = Color.rgb(74, 68, 120), ownedInk = Color.rgb(184, 177, 223),
        locked = Color.rgb(58, 52, 102), lockedIcon = Color.rgb(74, 68, 120),
        energyNum = Color.rgb(56, 242, 199), energyBar = Color.rgb(56, 242, 199), energyTrack = Color.rgb(36, 31, 69),
        missile = Color.rgb(255, 154, 122), powerBomb = Color.rgb(255, 211, 107),
        marker = Color.rgb(56, 242, 199), markerTip = Color.WHITE,
        typeface = medium)

    /** Mockup C2: Chozo gold, cyan for you and the tapped room. */
    val CHOZO = MapTheme("chozo", "Chozo",
        bg = Color.rgb(15, 10, 4),
        curA = Color.argb(140, 240, 213, 144), curB = Color.argb(180, 255, 243, 196), curLine = Color.rgb(255, 248, 224),
        expFill = Color.argb(60, 201, 138, 27), expLine = Color.rgb(240, 180, 60),
        mapFill = Color.argb(34, 90, 69, 32), mapLine = Color.argb(210, 122, 98, 52),
        selected = Color.rgb(92, 225, 230),
        accent = Color.rgb(240, 180, 60), accentInk = Color.rgb(255, 243, 196),
        text = Color.rgb(255, 243, 196), dim = Color.rgb(184, 154, 98),
        panel = Color.rgb(15, 10, 4), edge = Color.rgb(90, 69, 32),
        owned = Color.rgb(107, 84, 38), ownedInk = Color.rgb(224, 196, 138),
        locked = Color.rgb(61, 46, 20), lockedIcon = Color.rgb(90, 69, 32),
        energyNum = Color.rgb(240, 180, 60), energyBar = Color.rgb(240, 180, 60), energyTrack = Color.rgb(61, 46, 20),
        missile = Color.rgb(255, 154, 92), powerBomb = Color.rgb(255, 207, 74),
        marker = Color.rgb(92, 225, 230), markerTip = Color.WHITE,
        typeface = condensed)

    /** The in-game pause map: orange explored rooms, gold current room, pale blue map-station rooms and text
     *  (colours sampled from a screenshot of the Chozo Ruins map, 2026-11-23). */
    val CLASSIC = MapTheme("classic", "Classic",
        bg = Color.rgb(8, 8, 4),
        curA = Color.argb(170, 150, 110, 36), curB = Color.argb(215, 200, 160, 72), curLine = Color.rgb(232, 208, 184),
        expFill = Color.argb(80, 190, 95, 20), expLine = Color.rgb(235, 130, 36),
        mapFill = Color.argb(40, 70, 110, 140), mapLine = Color.argb(230, 100, 150, 190),
        selected = Color.rgb(150, 206, 245),
        accent = Color.rgb(150, 206, 245), accentInk = Color.rgb(220, 240, 255),
        text = Color.rgb(170, 214, 245), dim = Color.rgb(100, 136, 160),
        panel = Color.rgb(6, 10, 14), edge = Color.rgb(40, 62, 80),
        owned = Color.rgb(60, 92, 116), ownedInk = Color.rgb(150, 200, 235),
        locked = Color.rgb(34, 50, 64), lockedIcon = Color.rgb(52, 76, 96),
        energyNum = Color.rgb(150, 206, 245), energyBar = Color.rgb(150, 206, 245), energyTrack = Color.rgb(30, 46, 60),
        missile = Color.rgb(240, 130, 40), powerBomb = Color.rgb(255, 210, 90),
        marker = Color.rgb(90, 200, 60), markerTip = Color.rgb(235, 50, 35),
        typeface = condensed)

    val all = listOf(PHAZON, CYAN, CHOZO, CLASSIC)
    var current: MapTheme = CLASSIC // the default (user, 2026-12-23)

    /** Prime 2 Dark Aether look of each theme (mockup "Dark Aether map looks", Option 1): background, rooms and
     *  chrome dimmer and warmer toward rose, like the in-game Dark Map; accent, marker, HUD amounts and door colours
     *  stay. Classic = the in-game Dark Map's colours. */
    private val darkOf = mapOf(
        // Rose shift like the in-game Dark Map (mockup "Rose shift", picked 2026-11-24): rooms dimmer, less colourful
        // and warmer, the current room a soft pink; each theme keeps its highlight colour.
        PHAZON.id to PHAZON.copy(bg = Color.rgb(16, 8, 12),
            curA = Color.argb(150, 180, 120, 145), curB = Color.argb(205, 215, 160, 180), curLine = Color.rgb(235, 200, 215),
            expFill = Color.argb(87, 150, 60, 90), expLine = Color.rgb(170, 100, 130),
            mapFill = Color.argb(51, 90, 50, 70), mapLine = Color.argb(204, 140, 95, 120),
            text = Color.rgb(240, 225, 232), dim = Color.rgb(170, 135, 150),
            panel = Color.rgb(16, 8, 12), edge = Color.rgb(60, 32, 46),
            owned = Color.rgb(95, 58, 76), ownedInk = Color.rgb(205, 170, 188),
            locked = Color.rgb(70, 40, 54), lockedIcon = Color.rgb(95, 58, 76), energyTrack = Color.rgb(46, 26, 36)),
        CYAN.id to CYAN.copy(bg = Color.rgb(10, 10, 14),
            curA = Color.argb(120, 165, 140, 160), curB = Color.argb(191, 200, 175, 190), curLine = Color.rgb(225, 215, 225),
            expFill = Color.argb(82, 110, 90, 120), expLine = Color.rgb(130, 150, 165),
            mapFill = Color.argb(51, 70, 70, 90), mapLine = Color.argb(204, 110, 120, 140),
            text = Color.rgb(210, 225, 232), dim = Color.rgb(130, 145, 160),
            panel = Color.rgb(10, 10, 14), edge = Color.rgb(40, 48, 62),
            owned = Color.rgb(70, 84, 100), ownedInk = Color.rgb(160, 185, 200),
            locked = Color.rgb(36, 42, 54), lockedIcon = Color.rgb(56, 66, 80), energyTrack = Color.rgb(24, 28, 38)),
        CHOZO.id to CHOZO.copy(bg = Color.rgb(16, 9, 6),
            curA = Color.argb(140, 185, 135, 115), curB = Color.argb(191, 220, 170, 150), curLine = Color.rgb(240, 215, 200),
            expFill = Color.argb(82, 150, 85, 60), expLine = Color.rgb(175, 115, 95),
            mapFill = Color.argb(46, 90, 55, 40), mapLine = Color.argb(209, 140, 100, 80),
            text = Color.rgb(245, 225, 205), dim = Color.rgb(175, 140, 115),
            panel = Color.rgb(16, 9, 6), edge = Color.rgb(66, 40, 26),
            owned = Color.rgb(100, 66, 46), ownedInk = Color.rgb(215, 180, 150),
            locked = Color.rgb(56, 34, 22), lockedIcon = Color.rgb(66, 40, 26), energyTrack = Color.rgb(56, 34, 22)),
        // Sampled from the in-game Dark Map (Dark Oasis, 2026-11-24): dim rose-brown rooms on warm black, the current
        // room a muted pink (~121,85,87), faint mauve outlines; text and frame stay pale blue.
        CLASSIC.id to CLASSIC.copy(bg = Color.rgb(14, 9, 7),
            curA = Color.argb(170, 150, 100, 100), curB = Color.argb(215, 180, 125, 125), curLine = Color.rgb(205, 165, 172),
            expFill = Color.argb(80, 150, 72, 62), expLine = Color.rgb(140, 92, 100),
            mapFill = Color.argb(40, 110, 80, 100), mapLine = Color.argb(200, 120, 95, 115)))

    /** Dark Aether is on screen (set by PrimeMapView.darkWorld). */
    var darkShown = false
    /** The colours to draw with: the chosen theme, or its Dark Aether variant. */
    val shown: MapTheme get() = if (darkShown) darkOf[current.id] ?: current else current

    fun byId(id: String?) = all.firstOrNull { it.id == id } ?: CLASSIC
    fun next(t: MapTheme) = all[(all.indexOf(t) + 1) % all.size]
}

private fun shade(c: Int, k: Float) = ColorUtils.blendARGB(c, Color.BLACK, k)

/** Map icons (bracketed letters, arrows) and the hint "?", with their own paints so the GL thread can draw them
 *  into its icon atlas while the UI thread draws the legend. */
class IconPainter {
    private val fill = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.FILL }
    private val line = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE; strokeCap = Paint.Cap.ROUND }
    private val text = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.BLACK; textSize = 22f; textAlign = Paint.Align.CENTER; isFakeBoldText = true
    }
    private val path = Path()

    fun icon(canvas: Canvas, kind: Kind, x: Float, y: Float, r: Float) {
        when (kind) {
            Kind.ARROW_UP, Kind.ARROW_DOWN -> {
                val s = if (kind == Kind.ARROW_UP) -1f else 1f
                path.reset()
                path.moveTo(x, y + s * r * 0.8f)
                path.lineTo(x - r * 0.7f, y - s * r * 0.5f)
                path.lineTo(x + r * 0.7f, y - s * r * 0.5f)
                path.close()
                fill.color = kind.color; canvas.drawPath(path, fill)
            }
            Kind.LANDING -> { // Prime 3's Key: a gunship in an orange ring
                fill.color = Color.argb(150, 0, 0, 0); canvas.drawCircle(x, y, r, fill)
                line.color = kind.color; line.strokeWidth = r * 0.16f; canvas.drawCircle(x, y, r * 0.9f, line)
                path.reset() // ship seen from above: nose up, swept wings
                path.moveTo(x, y - r * 0.55f)
                path.lineTo(x + r * 0.55f, y + r * 0.35f); path.lineTo(x + r * 0.2f, y + r * 0.2f)
                path.lineTo(x, y + r * 0.45f); path.lineTo(x - r * 0.2f, y + r * 0.2f)
                path.lineTo(x - r * 0.55f, y + r * 0.35f); path.close()
                fill.color = kind.color; canvas.drawPath(path, fill)
            }
            else -> {
                val letter = when (kind) {
                    Kind.SAVE -> "S"; Kind.MISSILE, Kind.MAP_STATION -> "M"; Kind.ELEVATOR -> "E"
                    Kind.TRANSLATOR -> "T"; Kind.PORTAL -> "P"; Kind.AMMO -> "A"; else -> return
                }
                fill.color = Color.argb(150, 0, 0, 0)
                canvas.drawRect(x - r, y - r, x + r, y + r, fill)
                line.color = Color.WHITE; line.strokeWidth = 3f
                val c = r * 0.45f
                for (sx in -1..1 step 2) for (sy in -1..1 step 2) {
                    val cx0 = x + sx * r; val cy0 = y + sy * r
                    canvas.drawLine(cx0, cy0, cx0 - sx * c, cy0, line)
                    canvas.drawLine(cx0, cy0, cx0, cy0 - sy * c, line)
                }
                text.color = Color.WHITE; text.textSize = r * 1.3f
                canvas.drawText(letter, x, y + text.textSize * 0.36f, text)
            }
        }
    }

    /** The in-game hint icon: a ring with "?" and a small pointer below it; (x, y) = ring centre. */
    fun hint(canvas: Canvas, x: Float, y: Float, r: Float) {
        path.reset()
        path.moveTo(x - r * 0.38f, y + r * 0.92f); path.lineTo(x + r * 0.38f, y + r * 0.92f)
        path.lineTo(x, y + r * 1.4f); path.close()
        fill.color = Color.argb(170, 0, 0, 0); canvas.drawCircle(x, y, r, fill)
        fill.color = Color.WHITE; canvas.drawPath(path, fill)
        line.color = Color.WHITE; line.strokeWidth = r * 0.16f
        canvas.drawCircle(x, y, r, line)
        text.color = Color.WHITE; text.textSize = r * 1.45f
        canvas.drawText("?", x, y + text.textSize * 0.36f, text)
    }
}
private fun panelA(t: MapTheme, alpha: Int) = ColorUtils.setAlphaComponent(t.panel, alpha)

/** Line icons drawn with the given stroke paint, centred on (x, y), r = half size. */
object Icons {
    private val path = Path()
    private val oval = RectF()

    private fun fill(p: Paint, block: () -> Unit) {
        val st = p.style; p.style = Paint.Style.FILL; block(); p.style = st
    }

    fun follow(c: Canvas, p: Paint, x: Float, y: Float, r: Float) {
        c.drawCircle(x, y, r * 0.55f, p)
        fill(p) { c.drawCircle(x, y, r * 0.18f, p) }
        c.drawLine(x, y - r, x, y - r * 0.7f, p); c.drawLine(x, y + r * 0.7f, x, y + r, p)
        c.drawLine(x - r, y, x - r * 0.7f, y, p); c.drawLine(x + r * 0.7f, y, x + r, y, p)
    }

    fun world(c: Canvas, p: Paint, x: Float, y: Float, r: Float) {
        c.drawCircle(x, y, r * 0.85f, p)
        oval.set(x - r * 0.38f, y - r * 0.85f, x + r * 0.38f, y + r * 0.85f); c.drawOval(oval, p)
        c.drawLine(x - r * 0.85f, y, x + r * 0.85f, y, p)
    }

    fun compass(c: Canvas, p: Paint, x: Float, y: Float, r: Float) {
        c.drawCircle(x, y, r * 0.85f, p)
        path.reset(); path.moveTo(x, y - r * 0.6f); path.lineTo(x + r * 0.22f, y); path.lineTo(x - r * 0.22f, y); path.close()
        fill(p) { c.drawPath(path, p) }
        path.reset(); path.moveTo(x, y + r * 0.6f); path.lineTo(x + r * 0.22f, y); path.lineTo(x - r * 0.22f, y); path.close()
        c.drawPath(path, p)
    }

    /** Legend toggle: three bulleted lines. */
    fun legend(c: Canvas, p: Paint, x: Float, y: Float, r: Float) {
        for (k in -1..1) {
            val ly = y + k * r * 0.55f
            c.drawLine(x - r * 0.35f, ly, x + r * 0.85f, ly, p)
            fill(p) { c.drawCircle(x - r * 0.75f, ly, p.strokeWidth * 0.75f, p) }
        }
    }


    fun lock(c: Canvas, p: Paint, x: Float, y: Float, r: Float) {
        oval.set(x - r * 0.65f, y - r * 0.1f, x + r * 0.65f, y + r * 0.8f)
        c.drawRoundRect(oval, r * 0.15f, r * 0.15f, p)
        oval.set(x - r * 0.4f, y - r * 0.8f, x + r * 0.4f, y + r * 0.1f)
        c.drawArc(oval, 180f, 180f, false, p)
        c.drawLine(x - r * 0.4f, y - r * 0.35f, x - r * 0.4f, y - r * 0.1f, p)
        c.drawLine(x + r * 0.4f, y - r * 0.35f, x + r * 0.4f, y - r * 0.1f, p)
    }

    // beams
    fun power(c: Canvas, p: Paint, x: Float, y: Float, r: Float) {
        c.drawCircle(x, y, r * 0.8f, p); fill(p) { c.drawCircle(x, y, r * 0.32f, p) }
    }

    fun wave(c: Canvas, p: Paint, x: Float, y: Float, r: Float) {
        path.reset(); path.moveTo(x - r, y)
        path.cubicTo(x - r * 0.5f, y - r * 1.2f, x - r * 0.5f, y - r * 1.2f, x, y)
        path.cubicTo(x + r * 0.5f, y + r * 1.2f, x + r * 0.5f, y + r * 1.2f, x + r, y)
        c.drawPath(path, p)
    }

    fun ice(c: Canvas, p: Paint, x: Float, y: Float, r: Float) {
        for (k in 0 until 3) {
            val a = Math.PI / 3 * k; val dx = (cos(a) * r * 0.9).toFloat(); val dy = (sin(a) * r * 0.9).toFloat()
            c.drawLine(x - dx, y - dy, x + dx, y + dy, p)
        }
    }

    fun plasma(c: Canvas, p: Paint, x: Float, y: Float, r: Float) {
        c.drawCircle(x, y, r * 0.35f, p)
        for (k in 0 until 8) {
            val a = Math.PI / 4 * k; val cx = cos(a).toFloat(); val cy = sin(a).toFloat()
            c.drawLine(x + cx * r * 0.55f, y + cy * r * 0.55f, x + cx * r * 0.95f, y + cy * r * 0.95f, p)
        }
    }

    // visors
    fun combat(c: Canvas, p: Paint, x: Float, y: Float, r: Float) {
        c.drawCircle(x, y, r * 0.7f, p)
        c.drawLine(x, y - r, x, y - r * 0.35f, p); c.drawLine(x, y + r * 0.35f, x, y + r, p)
        c.drawLine(x - r, y, x - r * 0.35f, y, p); c.drawLine(x + r * 0.35f, y, x + r, y, p)
    }

    fun scan(c: Canvas, p: Paint, x: Float, y: Float, r: Float) {
        val k = r * 0.4f
        for (sx in -1..1 step 2) for (sy in -1..1 step 2) {
            val cx = x + sx * r * 0.85f; val cy = y + sy * r * 0.85f
            c.drawLine(cx, cy, cx - sx * k, cy, p); c.drawLine(cx, cy, cx, cy - sy * k, p)
        }
        c.drawLine(x - r * 0.45f, y, x + r * 0.45f, y, p)
    }

    /** Prime 3 Command Visor: the gunship from above inside a targeting circle (stroked, like the other visors). */
    fun command(c: Canvas, p: Paint, x: Float, y: Float, r: Float) {
        c.drawCircle(x, y, r * 0.95f, p)
        path.reset(); path.moveTo(x, y - r * 0.6f)
        path.lineTo(x + r * 0.6f, y + r * 0.4f); path.lineTo(x, y + r * 0.15f)
        path.lineTo(x - r * 0.6f, y + r * 0.4f); path.close()
        c.drawPath(path, p)
    }

    fun thermal(c: Canvas, p: Paint, x: Float, y: Float, r: Float) {
        for (k in -1..1) {
            val cx = x + k * r * 0.5f
            path.reset(); path.moveTo(cx, y + r * 0.85f)
            path.cubicTo(cx - r * 0.3f, y + r * 0.3f, cx + r * 0.3f, y - r * 0.3f, cx, y - r * 0.85f)
            c.drawPath(path, p)
        }
    }

    private fun eyeOutline(c: Canvas, p: Paint, x: Float, y: Float, r: Float) {
        path.reset(); path.moveTo(x - r, y)
        path.quadTo(x, y - r * 1.1f, x + r, y); path.quadTo(x, y + r * 1.1f, x - r, y); path.close()
        c.drawPath(path, p)
    }

    fun xray(c: Canvas, p: Paint, x: Float, y: Float, r: Float) {
        eyeOutline(c, p, x, y, r); c.drawCircle(x, y, r * 0.3f, p)
    }

    // Prime 2 beams and visors
    fun darkBeam(c: Canvas, p: Paint, x: Float, y: Float, r: Float) { // eclipse
        c.drawCircle(x, y, r * 0.8f, p); fill(p) { c.drawCircle(x + r * 0.22f, y - r * 0.12f, r * 0.5f, p) }
    }

    fun lightBeam(c: Canvas, p: Paint, x: Float, y: Float, r: Float) { // sun: disc and 4 long rays
        fill(p) { c.drawCircle(x, y, r * 0.3f, p) }
        for (k in 0 until 4) {
            val a = Math.PI / 4 + Math.PI / 2 * k; val cx = cos(a).toFloat(); val cy = sin(a).toFloat()
            c.drawLine(x + cx * r * 0.5f, y + cy * r * 0.5f, x + cx * r, y + cy * r, p)
        }
        c.drawLine(x, y - r * 0.5f, x, y - r * 0.75f, p); c.drawLine(x, y + r * 0.5f, x, y + r * 0.75f, p)
        c.drawLine(x - r * 0.5f, y, x - r * 0.75f, y, p); c.drawLine(x + r * 0.5f, y, x + r * 0.75f, y, p)
    }

    fun annihilator(c: Canvas, p: Paint, x: Float, y: Float, r: Float) { // half dark, half light
        c.drawCircle(x, y, r * 0.8f, p)
        oval.set(x - r * 0.8f, y - r * 0.8f, x + r * 0.8f, y + r * 0.8f)
        fill(p) { c.drawArc(oval, 90f, 180f, true, p) }
    }

    fun echo(c: Canvas, p: Paint, x: Float, y: Float, r: Float) { // sound waves from a point
        fill(p) { c.drawCircle(x - r * 0.6f, y, r * 0.16f, p) }
        for (k in 1..3) {
            val rr = r * 0.4f * k
            oval.set(x - r * 0.6f - rr, y - rr, x - r * 0.6f + rr, y + rr)
            c.drawArc(oval, -40f, 80f, false, p)
        }
    }

    fun darkVisor(c: Canvas, p: Paint, x: Float, y: Float, r: Float) { // eye with a solid pupil
        eyeOutline(c, p, x, y, r); fill(p) { c.drawCircle(x, y, r * 0.32f, p) }
    }

    // ammo
    // ---- ammo: filled icons in the colour of p, shaded with white/black overlays (canvas mockups O2 / S4).
    // Shapes live in a 48x48 box centred on (x, y); r = half the drawn size.
    private val ammoFill = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.FILL }

    private fun poly(vararg xy: Float) = Path().apply {
        moveTo(xy[0], xy[1]); var i = 2
        while (i < xy.size) { lineTo(xy[i], xy[i + 1]); i += 2 }
        close()
    }

    // Missile pointing +x (drawn rotated to point up-left, like the game's missile badge).
    private val misFinTop = poly(17f, 20f, 10f, 12.5f, 6.5f, 12.5f, 11f, 20f)
    private val misFinBot = poly(17f, 28f, 10f, 35.5f, 6.5f, 35.5f, 11f, 28f)
    private val misNozzle = poly(11f, 21.5f, 7f, 22.5f, 7f, 25.5f, 11f, 26.5f)
    private val misBody = Path().apply { addRoundRect(RectF(10.5f, 20f, 28f, 28f), 1f, 1f, Path.Direction.CW) }
    private val misCollar = Path().apply { addRect(27.5f, 19.2f, 30.7f, 28.8f, Path.Direction.CW) }
    private val misNose = Path().apply {
        moveTo(30.5f, 19.6f); quadTo(40.5f, 20.6f, 44.5f, 24f); quadTo(40.5f, 27.4f, 30.5f, 28.4f); close()
    }
    private val misNoseTop = Path().apply { moveTo(30.5f, 19.6f); quadTo(40.5f, 20.6f, 44.5f, 24f); lineTo(30.5f, 24f); close() }
    private val misNoseBot = Path().apply { moveTo(30.5f, 24f); lineTo(44.5f, 24f); quadTo(40.5f, 27.4f, 30.5f, 28.4f); close() }
    private val misHigh = Path().apply { addRect(10.5f, 20f, 27.5f, 22.6f, Path.Direction.CW) }
    private val misShade = Path().apply { addRect(10.5f, 25.6f, 27.5f, 28f, Path.Direction.CW) }

    private fun shadeFill(c: Canvas, path: Path, base: Int, white: Boolean, alpha: Float) {
        ammoFill.color = base; c.drawPath(path, ammoFill)
        ammoFill.color = if (white) Color.argb((alpha * 255).toInt(), 255, 255, 255) else Color.argb((alpha * 255).toInt(), 0, 0, 0)
        c.drawPath(path, ammoFill)
    }

    fun missile(c: Canvas, p: Paint, x: Float, y: Float, r: Float) {
        val base = p.color
        c.save()
        c.translate(x, y); c.rotate(-135f); c.scale(r * 2f / 48f * 1.08f, r * 2f / 48f * 1.08f); c.translate(-24f, -24f)
        ammoFill.color = base
        c.drawPath(misFinTop, ammoFill)
        shadeFill(c, misFinBot, base, false, 0.35f)
        shadeFill(c, misNozzle, base, false, 0.45f)
        ammoFill.color = base; c.drawPath(misBody, ammoFill); c.drawPath(misNose, ammoFill)
        shadeFill(c, misCollar, base, true, 0.4f)
        ammoFill.color = Color.argb(82, 255, 255, 255); c.drawPath(misHigh, ammoFill)
        ammoFill.color = Color.argb(56, 255, 255, 255); c.drawPath(misNoseTop, ammoFill)
        ammoFill.color = Color.argb(77, 0, 0, 0); c.drawPath(misShade, ammoFill); c.drawPath(misNoseBot, ammoFill)
        c.restore()
    }

    // Power Bomb: four long + four short rays (cross flare) around a small glowing core.
    private val pbStar = poly(24f, 1f, 26.3f, 18.5f, 33.9f, 14.1f, 29.5f, 21.7f, 47f, 24f, 29.5f, 26.3f, 33.9f, 33.9f,
        26.3f, 29.5f, 24f, 47f, 21.7f, 29.5f, 14.1f, 33.9f, 18.5f, 26.3f, 1f, 24f, 18.5f, 21.7f, 14.1f, 14.1f, 21.7f, 18.5f)

    fun powerBomb(c: Canvas, p: Paint, x: Float, y: Float, r: Float) {
        val base = p.color
        c.save()
        c.translate(x, y); c.scale(r * 2f / 48f, r * 2f / 48f); c.translate(-24f, -24f)
        ammoFill.color = ColorUtils.setAlphaComponent(base, 191); c.drawPath(pbStar, ammoFill)
        ammoFill.color = ColorUtils.setAlphaComponent(base, 90); c.drawCircle(24f, 24f, 10f, ammoFill)
        ammoFill.color = base; c.drawCircle(24f, 24f, 6.5f, ammoFill)
        ammoFill.color = Color.argb(242, 255, 255, 255); c.drawCircle(24f, 24f, 3.5f, ammoFill)
        c.restore()
    }
}

private fun iconPaint(width: Float) = Paint(Paint.ANTI_ALIAS_FLAG).apply {
    style = Paint.Style.STROKE; strokeWidth = width; strokeCap = Paint.Cap.ROUND; strokeJoin = Paint.Join.ROUND
}
private const val MARKER_SIZE = 0.085f // Samus marker length as a fraction of the view width
private const val DEFAULT_PITCH = 47f
/** Tool rail position on the bottom screen (top and right margins). */
private const val RAIL_TOP = 128f
/** Following Samus: how far below the centre her marker sits, as a fraction of the view height. */
private const val FOLLOW_LOWER = 0.2f
private const val RAIL_RIGHT = 20f
/** After a manual orbit in Rotate mode, wait this long before turning back to Samus's heading. */
private const val ORBIT_HOLD_MS = 2000L
/** Rotate mode: the camera yaw follows Samus's facing with this time constant (s). Samus is read every
 *  display frame, so this only takes the edge off frame-timing steps. */
private const val YAW_TAU = 0.03f
/** Redraw at least this often while nothing moves (the current room pulses). */
private const val IDLE_REDRAW_MS = 50L
/** Poll at most ~60 times a second (a little under 16.7 ms, so on the Thor's 60 Hz panels every vsync polls). */
private const val MIN_POLL_NS = 14_000_000L
/** Thick lines (room outlines, door edges, marker edges): anti-aliasing fringe width in pixels (shader FE). */
const val FRINGE = 0.8f
/** Explored and current rooms: soft glow under the outline, this many times its width, at this fraction of its alpha. */
const val GLOW_WIDTH = 3.5f
const val GLOW_ALPHA = 0.2f
/** Outline of the selected (tapped) room. */
const val SEL_WIDTH = 3.4f
/** Door slab half extents along its local axes: thickness, width, height. */
val DOOR_EXT = floatArrayOf(0.45f, 1.7f, 1.1f)
/** Door slab faces as 4 corners each; corner i is bit 2 = +X, bit 1 = +Y, bit 0 = +Z. */
val DOOR_FACES = arrayOf(
    intArrayOf(0, 1, 3, 2), intArrayOf(4, 6, 7, 5), // -X, +X (door faces)
    intArrayOf(0, 4, 5, 1), intArrayOf(2, 3, 7, 6), // -Y, +Y (sides)
    intArrayOf(0, 2, 6, 4), intArrayOf(1, 5, 7, 3)  // -Z, +Z (bottom, top)
)
/** Door face shading per face (the GL vertex shader repeats it). */
val DOOR_SHADE = floatArrayOf(1f, 1f, 0.75f, 0.75f, 0.55f, 1.25f)
/** Samus marker triangles (corners into the 7 marker points), in draw order: left, right, back, bottom (sides), then
 *  the red tip over the left and right sides, each drawn when its side is. */
val MARKER_FACES = arrayOf(intArrayOf(0, 1, 3), intArrayOf(0, 3, 2), intArrayOf(1, 2, 3), intArrayOf(0, 2, 1),
    intArrayOf(0, 4, 6), intArrayOf(0, 6, 5))
/** Edge vignette over the map: transparent out to this fraction of the half diagonal, then to this alpha of black. */
const val VIGNETTE_START = 0.62f
const val VIGNETTE_ALPHA = 200
/** Map vertex batch size: below 32768 so 16-bit (signed Java short) indices stay positive. */
private const val BATCH_VERTS = 32000
private const val BATCH_INDICES = 96000
private const val DEFAULT_ZOOM = 250f // world units across the view (in-game map scale) // the tilt the user picked on the Thor (measured from a screenshot)

/** Layout of NativeLibrary.GetPrimeMapState() (built in MainAndroid.cpp from prime::MapTrackerState). */
private object PrimeMapState {
    const val VALID = 0
    const val WORLD_ID = 1
    const val XF = 2          // 12 floats, 3x4 row-major player transform
    const val INFO_OK = 14
    const val CUR_AREA = 15
    const val VISITED = 16    // 4 words, bit i = area i
    const val MAPPED = 20     // 4 words
    const val STATUS_OK = MAPPED + 4
    const val HEALTH = STATUS_OK + 1
    const val BEAM = HEALTH + 1        // 0 power, 1 ice, 2 wave, 3 plasma
    const val VISOR = BEAM + 1         // 0 combat, 1 x-ray, 2 scan, 3 thermal
    const val BALL = VISOR + 1         // CPlayer morph state: 0 standing, 1 morphed, 2/3 morphing/unmorphing
    const val POWERUPS = BALL + 1      // POWERUP_SLOTS x 2 words: capacity (= owned), amount
    const val POWERUP_SLOTS = 48     // Prime 1 uses 41, Prime 2 48
    const val DOOR_COUNT = POWERUPS + 2 * POWERUP_SLOTS
    const val DOORS = DOOR_COUNT + 1   // opened door editor ids
    // After the doors: zone count, then per zone MLVL + ZONE_WORDS words, then the hint count + HINT table indices
    // (hints the in-game map shows), then per zone (same order) its done map object count + ids.
    const val ZONE_VISITED = 0         // 4 words, bit i = area i
    const val ZONE_MAPPED = 4          // 4 words
    const val ZONE_STATION = 8         // 1 = the zone's Map Station was used
    const val ZONE_HI = 9              // high word of the zone's MLVL id (Prime 3; 0 in Prime 1/2)
    const val ZONE_WORDS = 10
    const val ZONE_STRIDE = 1 + ZONE_WORDS

    /** MLVL id of the zone record at o (its low word, then ZONE_WORDS words). */
    fun zoneId(st: DoubleArray, o: Int) = (st[o + 1 + ZONE_HI].toLong() shl 32) or st[o].toLong()
    // The last TAIL values (read from the end, so they must stay last in MainAndroid.cpp's array): this sample's
    // time, the previous sample's time (ns, the clock of System.nanoTime / Choreographer), the previous transform,
    // the high word of the world id (Prime 3's MLVL ids are 64-bit; 0 in Prime 1/2).
    const val TAIL = 2 + 12 + 1

    /** The MLVL id: WORLD_ID is its low word, the array's last value its high word. */
    fun worldId(st: DoubleArray) = (st[st.size - 1].toLong() shl 32) or st[WORLD_ID].toLong()
}

/** Samus's inventory and status from CPlayerState (Prime 1 powerup slot numbers). */
class PlayerStatus(val health: Int, val beam: Int, val visor: Int, private val pu: IntArray) {
    /** 0 for a slot outside the array (UNKNOWN_SLOT: a powerup whose slot isn't known yet). */
    fun capacity(slot: Int) = pu.getOrElse(slot * 2) { 0 }
    fun amount(slot: Int) = pu.getOrElse(slot * 2 + 1) { 0 }
    fun has(slot: Int) = capacity(slot) != 0

    override fun toString() = "hp=$health beam=$beam visor=$visor slots=" +
        (0 until pu.size / 2).filter { has(it) }.joinToString(",") { "$it:${amount(it)}/${capacity(it)}" }

    /** The HUD's CPlayerState slots in one game. */
    class Slots(val missiles: Int, val powerBombs: Int, val energyTanks: Int)

    companion object {
        const val MISSILES = 4
        const val POWER_BOMBS = 7
        const val ENERGY_TANKS = 24
        // Prime 2 (RAM dumps 2026-11-23/24): 42 Energy Tank (2 = the user's 2 tanks, energy 299), 43 Power Bomb,
        // 44 Missile.
        const val MISSILES_MP2 = 44
        const val POWER_BOMBS_MP2 = 43
        const val ENERGY_TANKS_MP2 = 42
        /** A slot outside the powerup array: never owned (Prime 3 missiles/tanks until found in RAM). */
        const val UNKNOWN_SLOT = 10_000
        private val SLOTS_MP1 = Slots(MISSILES, POWER_BOMBS, ENERGY_TANKS)
        private val SLOTS_MP2 = Slots(MISSILES_MP2, POWER_BOMBS_MP2, ENERGY_TANKS_MP2)
        // Prime 3 (RAM dumps p3D -> p3E 2026-11-26, the user's first missiles and energy tank): slot 4 Missile (5/5),
        // slot 20 Energy Tank (1/1, energy 99 -> 199). Slot 21 also changed (0/100 -> 2/102; unknown). Power bombs
        // not found yet.
        private val SLOTS_MP3 = Slots(4, UNKNOWN_SLOT, 20)
        fun slots(game: Int) = when (game) { 2 -> SLOTS_MP2; 3 -> SLOTS_MP3; else -> SLOTS_MP1 }

        /** Parses the JNI state; returns [prev] itself when nothing changed. */
        fun from(st: DoubleArray, prev: PlayerStatus?): PlayerStatus? {
            if (st.size <= PrimeMapState.DOOR_COUNT || st[PrimeMapState.STATUS_OK] != 1.0) return null
            val health = st[PrimeMapState.HEALTH]
            // Junk data (wrong game/version) gives absurd numbers: show nothing rather than garbage.
            if (health.isNaN() || health < 0 || health > 2000) return null
            val hp = health.toInt(); val beam = st[PrimeMapState.BEAM].toInt(); val visor = st[PrimeMapState.VISOR].toInt()
            val pu = IntArray(PrimeMapState.POWERUP_SLOTS * 2) { st[PrimeMapState.POWERUPS + it].toInt() }
            if (prev != null && prev.health == hp && prev.beam == beam && prev.visor == visor &&
                prev.pu.contentEquals(pu)) return prev
            return PlayerStatus(hp, beam, visor, pu)
        }
    }
}

// ---- Map object kinds (MP1 and MP2 mappable object types) ----
enum class Kind(val label: String, val color: Int, val isDoor: Boolean = false) {
    DOOR_BLUE("Any Beam", Color.rgb(40, 110, 230), true),
    DOOR_PURPLE("Wave Beam", Color.rgb(140, 50, 210), true),
    DOOR_WHITE("Ice Beam", Color.rgb(235, 238, 245), true),
    DOOR_RED("Plasma Beam", Color.rgb(200, 30, 30), true),
    DOOR_SHIELD("Locked", Color.rgb(95, 95, 100), true),
    // Prime 2 doors and blast shields, coloured like the in-game Key swatches (screenshot 2026-11-24).
    DOOR_DARK("Dark Beam", Color.rgb(16, 16, 20), true),
    DOOR_LIGHT("Light Beam", Color.rgb(235, 238, 245), true),
    DOOR_ANNIHILATOR("Annihilator Beam", Color.rgb(78, 78, 82), true),
    DOOR_MISSILE("Missile", Color.rgb(200, 30, 30), true),
    DOOR_SUPER_MISSILE("Super Missile", Color.rgb(90, 170, 80), true),
    DOOR_SEEKER("Seeker Missile", Color.rgb(125, 80, 145), true),
    DOOR_POWER_BOMB("Power Bomb", Color.rgb(230, 225, 70), true),
    ELEVATOR("Elevator", Color.WHITE),
    MISSILE("Missile Recharge", Color.WHITE),
    SAVE("Save Station", Color.WHITE),
    TRANSLATOR("Translator", Color.WHITE),
    PORTAL("Portal", Color.WHITE),
    AMMO("Ammo Recharge", Color.WHITE),
    // Prime 3, coloured like its in-game Key (screenshot 2026-11-26). MAPA types 0 (Power
    // Beam), 3 (Missile) and 4 (white) are matched; the Key's other colours are legend rows until each is seen in
    // game, and doors of types 1, 2 and 5 are drawn DOOR3_UNKNOWN meanwhile.
    DOOR3_POWER("Power Beam Door", Color.rgb(91, 151, 239), true),
    DOOR3_UNKNOWN("", Color.rgb(120, 120, 128), true),
    KEY3_RED("Missile Door", Color.rgb(184, 48, 46), true), // MAPA type 3 (Norion, 2026-11-26)
    KEY3_WHITE("", Color.rgb(216, 216, 252), true), // MAPA type 4 (Norion Maintenance Station, 2026-11-27)
    KEY3_ORANGE("", Color.rgb(202, 118, 62), true),
    KEY3_YELLOW("", Color.rgb(213, 203, 94), true),
    KEY3_PURPLE("", Color.rgb(102, 55, 146), true),
    KEY3_GREEN("", Color.rgb(90, 167, 83), true),
    MAP_STATION("Map Station", Color.WHITE),
    LANDING("Landing Site", Color.rgb(203, 129, 84)),
    ARROW_UP("Up", Color.rgb(140, 255, 120)),
    ARROW_DOWN("Down", Color.rgb(255, 210, 80)),
    OTHER("", Color.GRAY);

    companion object {
        /** MP2 MAPA types (Retro Modding Wiki "MP2 Types", checked in game: an Agon Temple type-4 door is white =
         *  Light Beam). NOT the in-game Key's row order. 22 (energy controllers) and 24/25 (in-zone transports)
         *  are not in the Key and not drawn. */
        fun ofMp2(t: Int): Kind = when (t) {
            0 -> DOOR_BLUE; 1 -> DOOR_MISSILE; 2 -> DOOR_DARK; 3 -> DOOR_ANNIHILATOR
            4 -> DOOR_LIGHT; 5 -> DOOR_SUPER_MISSILE; 6 -> DOOR_SEEKER; 7 -> DOOR_POWER_BOMB
            16 -> ELEVATOR; 17 -> SAVE; 20 -> AMMO; 21 -> PORTAL; 23 -> TRANSLATOR
            else -> OTHER
        }

        /** MP3 MAPA types, from where they sit on the disc (2026-11-26): 0 Power Beam door, 3 Missile Door (the
         *  user's first missile door, Norion Conduit A, next to the Key's red "Missile Door" row), 4 the Key's white
         *  door (a white locked door in Norion Maintenance Station, 2026-11-27: the only special doors within 10 units
         *  of Samus were its two type-4 sides), 1/2/5 other doors (colours unknown until seen in game), 7 landing
         *  sites (airdocks), 9 save stations, 10 map stations (assumed: 2 objects). 13 (99, not in the in-game Key) is
         *  not drawn. */
        fun ofMp3(t: Int): Kind = when (t) {
            0 -> DOOR3_POWER; 3 -> KEY3_RED; 4 -> KEY3_WHITE; 1, 2, 5 -> DOOR3_UNKNOWN
            7 -> LANDING; 9 -> SAVE; 10 -> MAP_STATION
            else -> OTHER
        }

        fun of(game: Int, t: Int): Kind = if (game == 2) ofMp2(t) else if (game == 3) ofMp3(t) else when (t) {
            0, 5, 6 -> DOOR_BLUE
            1 -> DOOR_SHIELD
            2, 7, 8, 13 -> DOOR_WHITE
            3, 9, 10, 14 -> DOOR_PURPLE
            4, 11, 12, 15 -> DOOR_RED
            33 -> ELEVATOR
            34 -> SAVE
            37 -> MISSILE
            28, 30, 32 -> ARROW_UP
            27, 29, 31 -> ARROW_DOWN
            else -> OTHER
        }
    }
}

class MapObject(val kind: Kind, val xf: FloatArray, var areas: IntArray, var eids: LongArray)

class MapArea(
    val index: Int,
    val name: String,
    val bb: FloatArray, // world AABB: minx,miny,minz,maxx,maxy,maxz
    val vx: FloatArray, val vy: FloatArray, val vz: FloatArray,
    val tris: ShortArray,
    val segs: IntArray, // pairs of vertex indices
    val visMode: Int, // MAPA: 0 always, 1 visit or map station, 2 visit only, 3 never
    val dark: Boolean = false, // Prime 2: a Dark Aether room (same coordinates as its light twin)
    val shipLayer: Int = -1 // Prime 3 landing sites: the "Ship Landed" script layer, on while the gunship is parked here
) {
    val hidden get() = visMode == 3
    fun contains(x: Float, y: Float, z: Float, m: Float) =
        x >= bb[0] - m && x <= bb[3] + m && y >= bb[1] - m && y <= bb[4] + m &&
            z >= bb[2] - m && z <= bb[5] + m

    val volume get() = (bb[3] - bb[0]) * (bb[4] - bb[1]) * (bb[5] - bb[2])
    val cx = (bb[0] + bb[3]) / 2
    val cy = (bb[1] + bb[4]) / 2
    val cz = (bb[2] + bb[5]) / 2
    /** Where a hint "?" points: the centre top of the drawn map geometry (x, y, z). The world box can reach far above
     *  it (Prime 3 Generator A: box top 730, geometry top 628), which left the "?" floating above the room. */
    val hintAnchor: FloatArray by lazy {
        if (vz.isEmpty()) floatArrayOf(cx, cy, bb[5])
        else floatArrayOf((vx.min() + vx.max()) / 2, (vy.min() + vy.max()) / 2, vz.max())
    }
    /** Camera distance, set each frame before sorting (PrimeMapView.onDraw). */
    var sortKey = 0f
}

/** game = 1, 2 or 3 (Prime 1/2/3); darkName = Prime 2's Dark Aether name of the zone; doneEids = Prime 3's SAVW door
 *  table (editor id by bit index of CMapWorldInfo's done set). */
class MapWorld(val id: Long, val name: String, val areas: List<MapArea>, val objects: List<MapObject>,
               val game: Int = 1, val darkName: String = name, val doneEids: LongArray = LongArray(0)) {
    /** Editor id of a done map object as the core reports it: Prime 3 sends bit indices into its SAVW door table
     *  (doneEids; -1 for an index outside it), Prime 1/2 the ids themselves. */
    fun doneId(raw: Long): Long = if (doneEids.isEmpty()) raw else doneEids.getOrElse(raw.toInt()) { -1L }
    /** Indices into objects of the doors, in object order (the GL renderer's door slots). */
    val doors: IntArray by lazy { objects.indices.filter { objects[it].kind.isDoor }.toIntArray() }
    val bounds: FloatArray = run {
        val b = floatArrayOf(Float.MAX_VALUE, Float.MAX_VALUE, Float.MAX_VALUE,
            -Float.MAX_VALUE, -Float.MAX_VALUE, -Float.MAX_VALUE)
        for (a in areas) if (!a.hidden) for (i in 0 until 3) {
            b[i] = min(b[i], a.bb[i]); b[i + 3] = max(b[i + 3], a.bb[i + 3])
        }
        b
    }

    companion object {
        fun load(file: File, game: Int): MapWorld {
            val j = JSONObject(file.readText())
            val areas = ArrayList<MapArea>()
            val objects = ArrayList<MapObject>()
            val byKey = HashMap<String, MapObject>()
            val ja = j.getJSONArray("areas")
            for (i in 0 until ja.length()) {
                val a = ja.getJSONObject(i)
                val verts = a.getJSONArray("verts")
                val n = verts.length()
                val vx = FloatArray(n); val vy = FloatArray(n); val vz = FloatArray(n)
                for (k in 0 until n) {
                    val v = verts.getJSONArray(k)
                    vx[k] = v.getDouble(0).toFloat(); vy[k] = v.getDouble(1).toFloat(); vz[k] = v.getDouble(2).toFloat()
                }
                val tj = a.getJSONArray("tris")
                val tris = ShortArray(tj.length() * 3)
                for (k in 0 until tj.length()) {
                    val t = tj.getJSONArray(k)
                    for (c in 0 until 3) tris[k * 3 + c] = t.getInt(c).toShort()
                }
                val segs = ArrayList<Int>()
                val lj = a.getJSONArray("lines")
                for (k in 0 until lj.length()) {
                    val l = lj.getJSONArray(k)
                    for (q in 0 until l.length() - 1) { segs.add(l.getInt(q)); segs.add(l.getInt(q + 1)) }
                }
                val bbj = a.getJSONArray("waabb")
                val bb = FloatArray(6) { bbj.getDouble(it).toFloat() }
                val area = MapArea(i, a.optString("name"), bb, vx, vy, vz, tris, segs.toIntArray(), a.optInt("vis"),
                    a.optBoolean("dark"), a.optInt("ship_layer", -1))
                areas.add(area)
                val oj = a.optJSONArray("objs")
                if (oj != null && !area.hidden) for (k in 0 until oj.length()) {
                    val o = oj.getJSONObject(k)
                    val xj = o.optJSONArray("xf") ?: continue
                    val kind = Kind.of(game, o.getInt("type"))
                    // Prime 2 marks its elevators "never" (vis 3), yet the in-game map shows their "E". Prime 3's
                    // landing sites are mostly "never" too: they show while the ship is parked there (shipLanded).
                    if (o.optInt("vis") == 3 && !(game == 2 && kind == Kind.ELEVATOR) &&
                        !(game == 3 && kind == Kind.LANDING)) continue
                    val xf = FloatArray(12) { xj.getDouble(it).toFloat() }
                    // A door between two rooms is listed by both: keep one object, remember both owners.
                    // Prime 2's light and dark twins share positions but not their opened state: never merge them.
                    val key = "%b:%d:%.1f:%.1f:%.1f".format(area.dark, kind.ordinal, xf[3], xf[7], xf[11])
                    val prev = byKey[key]
                    val eid = o.optLong("eid")
                    if (prev != null) { prev.areas = prev.areas + i; prev.eids = prev.eids + eid }
                    else MapObject(kind, xf, intArrayOf(i), longArrayOf(eid)).also { objects.add(it); byKey[key] = it }
                }
            }
            val name = j.optString("name")
            val dj = j.optJSONArray("done_eids")
            val done = LongArray(dj?.length() ?: 0) { dj!!.getLong(it) }
            return MapWorld(mlvlOf(j.getString("mlvl")), name, areas, objects, game,
                j.optString("dark_name", name), done)
        }
    }
}

/** A Prime 1 or Prime 2 zone (MLVL) and where its node sits on the Zones overview (fractions of the view). */
class ZoneDef(val mlvl: Long, val name: String, val fx: Float, val fy: Float)

/** Elevator between two zones: area index in each zone's map data (the disc's MLVL area order). */
class ElevatorLink(val zoneA: Long, val areaA: Int, val zoneB: Long, val areaB: Int)

/** The game's HINT table (Trilogy MP1, read from RAM 2026-11-23): hint index -> (zone MLVL, area index).
 *  The core reports which hint the in-game map is showing; the "?" goes on that room. */
object Hints {
    private val T = Zones.TALLON; private val C = Zones.CHOZO; private val M = Zones.MAGMOOR
    private val P = Zones.PHENDRANA; private val N = Zones.MINES
    private val table: Array<Pair<Long, Int>> = arrayOf(
        C to 22, C to 39, C to 30, C to 49, P to 4, T to 14, C to 36, C to 9,          // 0-7
        C to 48, C to 48, C to 37, C to 24, M to 13, P to 16, T to 6, P to 14,          // 8-15
        P to 33, C to 41, P to 40, P to 24, C to 61, P to 53, T to 8, T to 43,          // 16-23
        N to 27, N to 6, T to 42, M to 20, M to 20, T to 42, N to 26, T to 16)          // 24-31
    /** Prime 2's HINT table (NoARAM.pak HINT_Hints, R3ME01, 2026-11-24): zone, area index, dark room. */
    private val G = Zones.GREAT_TEMPLE; private val A = Zones.AGON; private val B = Zones.TORVUS
    private val S = Zones.SANCTUARY; private val TG = Zones.TEMPLE
    private fun H(z: Long, area: Int, dark: Boolean = false) = HintLoc(z, area, dark)
    private val table2: Array<HintLoc> = run {
        val T = TG
        arrayOf(
        H(T, 43), H(T, 18), H(G, 7), H(T, 24), H(A, 39), H(A, 18), H(A, 25, true), // 0-6
        H(A, 52), H(A, 42), H(A, 67, true), H(A, 36, true), H(A, 27, true), H(A, 38, true), H(A, 50, true), // 7-13
        H(A, 39), H(G, 7), H(T, 30), H(B, 41), H(B, 31), H(B, 28, true), H(T, 7), // 14-20
        H(B, 66), H(B, 59, true), H(B, 32, true), H(B, 16, true), H(B, 53, true), H(B, 28, true), H(B, 41), // 21-27
        H(G, 7), H(T, 51), H(S, 55), H(S, 20), H(B, 60, true), H(S, 65), H(S, 44), // 28-34
        H(S, 53, true), H(S, 35, true), H(S, 50, true), H(S, 15, true), H(S, 55), H(G, 7), H(T, 42, true)) // 35-41
    }
    /** Prime 3's HINT table (MiscData.pak HINT_Hints, R3ME01, 2026-11-27; v3, 72 hints, only those with a map
     *  location listed): hint index -> rooms (zone MLVL, area index; checked against each location's MREA id). A
     *  hint with several rooms is a parent of single-room hints (e.g. 68 = 65-67). */
    private fun M3(z: String, area: Int) = HintLoc(mlvlOf(z), area)
    private val table3: Map<Int, List<HintLoc>> = mapOf(
        7 to listOf(M3("4b07619ab6125b33", 3)),
        14 to listOf(M3("38098524ef78b6d2", 15)),
        15 to listOf(M3("38098524ef78b6d2", 22)),
        17 to listOf(M3("38098524ef78b6d2", 6)),
        19 to listOf(M3("c37f4ad853284c78", 25)),
        21 to listOf(M3("106f7f4fefb651d9", 4)),
        22 to listOf(M3("38098524ef78b6d2", 20)),
        23 to listOf(M3("106f7f4fefb651d9", 10)),
        24 to listOf(M3("38098524ef78b6d2", 4)),
        25 to listOf(M3("38098524ef78b6d2", 22)),
        26 to listOf(M3("94bca72ab1cfec05", 2)),
        29 to listOf(M3("c37f4ad853284c78", 26)),
        30 to listOf(M3("e0f0622642e42cab", 16)),
        32 to listOf(M3("e0f0622642e42cab", 19)),
        33 to listOf(M3("e0f0622642e42cab", 4)),
        34 to listOf(M3("c37f4ad853284c78", 32)),
        35 to listOf(M3("e0f0622642e42cab", 4), M3("e0f0622642e42cab", 19), M3("c37f4ad853284c78", 32)),
        36 to listOf(M3("c133f919c108bdf9", 2)),
        37 to listOf(M3("9ba9292d588d6eb8", 19)),
        40 to listOf(M3("c37f4ad853284c78", 9)),
        44 to listOf(M3("c37f4ad853284c78", 24)),
        47 to listOf(M3("c37f4ad853284c78", 9)),
        48 to listOf(M3("cd79c43eb6c801fd", 2)),
        52 to listOf(M3("9f059b53561a9695", 33)),
        54 to listOf(M3("9ba9292d588d6eb8", 14)),
        55 to listOf(M3("9f059b53561a9695", 13)),
        56 to listOf(M3("9ba9292d588d6eb8", 14), M3("9f059b53561a9695", 13)),
        57 to listOf(M3("9f059b53561a9695", 3)),
        59 to listOf(M3("6fb8ef2a9523c343", 24)),
        65 to listOf(M3("6fb8ef2a9523c343", 12)),
        66 to listOf(M3("6fb8ef2a9523c343", 18)),
        67 to listOf(M3("6fb8ef2a9523c343", 15)),
        68 to listOf(M3("6fb8ef2a9523c343", 12), M3("6fb8ef2a9523c343", 15), M3("6fb8ef2a9523c343", 18)),
        69 to listOf(M3("37a9e86f0a0caf6f", 17)),
        70 to listOf(M3("cd79c43eb6c801fd", 2)),
        71 to listOf(M3("9f059b53561a9695", 10)))
    /** The rooms a hint points at (Prime 3 hints can have several; none for an unknown index). */
    fun locations(game: Int, index: Int): List<HintLoc> = when (game) {
        3 -> table3[index] ?: emptyList()
        2 -> listOfNotNull(table2.getOrNull(index))
        else -> listOfNotNull(table.getOrNull(index)?.let { HintLoc(it.first, it.second) })
    }
}

/** An MLVL id written in hex (Prime 3's are 64-bit, so the top bit can be set). */
fun mlvlOf(hex: String): Long = java.lang.Long.parseUnsignedLong(hex, 16)

/** The room a hint points at; dark = a Prime 2 Dark Aether room. */
data class HintLoc(val zone: Long, val area: Int, val dark: Boolean = false)

class ZoneNode(val def: ZoneDef, val explored: Int, val home: Boolean, val name: String = def.name)
class ZoneLink(val a: ZoneDef, val b: ZoneDef, val elevator: Boolean)

object Zones {
    const val FRIGATE = 0x158efe17L; const val TALLON = 0x39f2de28L; const val CHOZO = 0x83f6ff6fL
    const val MAGMOOR = 0x3ef8237cL; const val PHENDRANA = 0xa8be6291L; const val MINES = 0xb1ac4d65L
    const val CRATER = 0xc13b09d1L
    // Prime 2 (Aether). Dark Aether shares each zone's MLVL, so it needs no nodes of its own.
    const val TEMPLE = 0x3bfa3effL; const val GREAT_TEMPLE = 0x863fcd72L; const val AGON = 0x42b935e4L
    const val TORVUS = 0x3dfd2249L; const val SANCTUARY = 0x1baa96c2L

    // Layout loosely follows Tallon IV: Tallon in the middle, the others around it; kept clear of the
    // top chips, the tool buttons (right edge) and the corner rings.
    val all = listOf(
        ZoneDef(FRIGATE, "Space Pirate Frigate", 0.80f, 0.24f),
        ZoneDef(CRATER, "Impact Crater", 0.56f, 0.22f),
        ZoneDef(TALLON, "Tallon Overworld", 0.56f, 0.44f),
        ZoneDef(CHOZO, "Chozo Ruins", 0.31f, 0.28f),
        ZoneDef(PHENDRANA, "Phendrana Drifts", 0.13f, 0.42f),
        ZoneDef(MAGMOOR, "Magmoor Caverns", 0.33f, 0.58f),
        ZoneDef(MINES, "Phazon Mines", 0.74f, 0.60f),
        // Aether: Temple Grounds in the middle with the Great Temple above it, Agon west, Torvus south-east,
        // Sanctuary north-east. Only one game's zones are ever explored, so the two sets never show together.
        ZoneDef(GREAT_TEMPLE, "Great Temple", 0.48f, 0.22f),
        ZoneDef(TEMPLE, "Temple Grounds", 0.48f, 0.44f),
        ZoneDef(AGON, "Agon Wastes", 0.17f, 0.36f),
        ZoneDef(TORVUS, "Torvus Bog", 0.70f, 0.60f),
        ZoneDef(SANCTUARY, "Sanctuary Fortress", 0.76f, 0.26f)) + mp3()

    /** Prime 3 (64-bit MLVL ids): one column per destination (Federation ships and Norion, then
     *  Bryyo, Elysia, the Pirate Homeworld), reached by gunship, so no links. Shown like the other games' zones:
     *  only once a room in them is visited. 08_Space (3 rooms, no map objects) and the one world state without a
     *  map file are left out. */
    private fun mp3(): List<ZoneDef> {
        fun z(id: String, name: String, x: Float, y: Float) = ZoneDef(mlvlOf(id), name, x, y)
        return listOf(
            z("37a9e86f0a0caf6f", "G.F.S. Olympus", 0.14f, 0.22f),
            z("6fb8ef2a9523c343", "Norion", 0.14f, 0.36f),
            z("c133f919c108bdf9", "G.F.S. Valhalla", 0.14f, 0.50f),
            z("9f059b53561a9695", "Bryyo Cliffside", 0.36f, 0.22f),
            z("9ba9292d588d6eb8", "Bryyo Fire", 0.36f, 0.36f),
            z("b0d67636d61f3868", "Bryyo Ice", 0.36f, 0.50f),
            z("cd79c43eb6c801fd", "Bryyo Seed", 0.36f, 0.64f),
            z("c37f4ad853284c78", "SkyTown, Elysia", 0.58f, 0.22f),
            z("e0f0622642e42cab", "Eastern SkyTown", 0.58f, 0.36f),
            z("94bca72ab1cfec05", "Elysia Seed", 0.58f, 0.50f),
            z("4b07619ab6125b33", "Phaaze", 0.58f, 0.64f),
            z("106f7f4fefb651d9", "Pirate Research", 0.80f, 0.22f),
            z("38098524ef78b6d2", "Pirate Command", 0.80f, 0.36f),
            z("dd1c4e18e7291bef", "Pirate Mines", 0.80f, 0.50f),
            z("de97d48188ca8c99", "Pirate Seed", 0.80f, 0.64f))
    }

    // Elevator pairs (area indices in PrimeMap/mp1/*.json, read from the disc).
    val elevators = listOf(
        ElevatorLink(TALLON, 14, CHOZO, 0),      // Chozo Ruins West <-> Tallon Overworld North
        ElevatorLink(TALLON, 22, CHOZO, 62),     // Chozo Ruins East <-> Tallon Overworld East
        ElevatorLink(TALLON, 41, CHOZO, 63),     // Chozo Ruins South <-> Tallon Overworld South
        ElevatorLink(TALLON, 23, MAGMOOR, 16),   // Magmoor Caverns East <-> Tallon Overworld West
        ElevatorLink(TALLON, 43, MINES, 0),      // Phazon Mines East <-> Tallon Overworld South
        ElevatorLink(CHOZO, 24, MAGMOOR, 0),     // Magmoor Caverns North <-> Chozo Ruins North
        ElevatorLink(MAGMOOR, 13, PHENDRANA, 0), // Phendrana Drifts North <-> Magmoor Caverns West
        ElevatorLink(MAGMOOR, 27, PHENDRANA, 29),// Phendrana Drifts South <-> Magmoor Caverns South
        ElevatorLink(MAGMOOR, 26, MINES, 25),    // Phazon Mines West <-> Magmoor Caverns South
        // Prime 2 (PrimeMap/mp2/*.json)
        ElevatorLink(TEMPLE, 54, GREAT_TEMPLE, 0), // Temple Transport A
        ElevatorLink(TEMPLE, 32, GREAT_TEMPLE, 8), // Temple Transport B
        ElevatorLink(TEMPLE, 9, GREAT_TEMPLE, 6),  // Temple Transport C
        ElevatorLink(TEMPLE, 24, AGON, 0),         // Transport to Agon Wastes <-> to Temple Grounds
        ElevatorLink(TEMPLE, 30, TORVUS, 0),       // Transport to Torvus Bog <-> to Temple Grounds
        ElevatorLink(TEMPLE, 51, SANCTUARY, 0),    // Transport to Sanctuary Fortress <-> to Temple Grounds
        ElevatorLink(AGON, 19, TORVUS, 33),        // Agon <-> Torvus
        ElevatorLink(AGON, 45, SANCTUARY, 19),     // Agon <-> Sanctuary
        ElevatorLink(TORVUS, 69, SANCTUARY, 25))   // Torvus <-> Sanctuary

    fun byId(id: Long) = all.firstOrNull { it.mlvl == id }

    /** The other end of an elevator room, or null. */
    fun destOf(zone: Long, area: Int): Pair<Long, Int>? {
        for (e in elevators) {
            if (e.zoneA == zone && e.areaA == area) return e.zoneB to e.areaB
            if (e.zoneB == zone && e.areaB == area) return e.zoneA to e.areaA
        }
        return null
    }
}

/** Orbit camera + perspective projection into view pixels. */
class OrbitCamera {
    var tx = 0f; var ty = 0f; var tz = 0f
    var yawDeg = 0f
    // Defaults match the in-game map screen (~47 deg tilt, ~250 units across).
    var pitchDeg = DEFAULT_PITCH // 90 = straight down
    var unitsAcross = DEFAULT_ZOOM
    private val fovHalf = Math.toRadians(25.0).toFloat()
    // basis
    var cx = 0f; var cy = 0f; var cz = 0f
    var rx = 0f; var ry = 0f; var rz = 0f
    var ux = 0f; var uy = 0f; var uz = 0f
    var fx = 0f; var fy = 0f; var fz = 0f
    var focal = 1f; var w2 = 0f; var h2 = 0f
    val near = 1f

    fun update(width: Int, height: Int) {
        val th = Math.toRadians(yawDeg.toDouble()); val ph = Math.toRadians(pitchDeg.toDouble())
        val dist = unitsAcross / 2f / tan(fovHalf)
        val ex = (cos(ph) * sin(th)).toFloat(); val ey = (-cos(ph) * cos(th)).toFloat(); val ez = sin(ph).toFloat()
        cx = tx + dist * ex; cy = ty + dist * ey; cz = tz + dist * ez
        fx = -ex; fy = -ey; fz = -ez
        rx = cos(th).toFloat(); ry = sin(th).toFloat(); rz = 0f
        // u = r x f
        ux = ry * fz - rz * fy; uy = rz * fx - rx * fz; uz = rx * fy - ry * fx
        w2 = width / 2f; h2 = height / 2f
        focal = min(width, height) / 2f / tan(fovHalf)
    }

    /** Writes screen x,y into out[o], out[o+1]; returns view depth (<= near means not visible). */
    fun project(x: Float, y: Float, z: Float, out: FloatArray, o: Int): Float {
        val dx = x - cx; val dy = y - cy; val dz = z - cz
        val d = dx * fx + dy * fy + dz * fz
        val vx = dx * rx + dy * ry + dz * rz
        val vy = dx * ux + dy * uy + dz * uz
        val zz = max(d, near)
        out[o] = w2 + vx * focal / zz
        out[o + 1] = h2 - vy * focal / zz
        return d
    }

    fun distTo(x: Float, y: Float, z: Float): Float {
        val dx = x - cx; val dy = y - cy; val dz = z - cz
        return dx * dx + dy * dy + dz * dz
    }

    fun worldPerPixel(width: Int, height: Int) = unitsAcross / min(width, height)
}

class PrimeMapView(context: Context) : View(context) {
    var world: MapWorld? = null
        set(v) { field = v; buffersFor = null }
    var status: String = WAITING
    var hasPlayer = false
    var px = 0f; var py = 0f; var pz = 0f
    var hx = 1f; var hy = 0f // facing on the ground plane
    /** The camera is still turning toward Samus's heading (poll() keeps redrawing every frame). */
    var turning = false
    private var lastFrameNs = 0L
    var currentArea: MapArea? = null
    /** null = discovery state unknown -> draw everything. */
    var visited: BooleanArray? = null
    var mapped: BooleanArray? = null
    /** This zone's Map Station was used: every "map station or visit" room is known. */
    var mapStation = false
    /** Map object ids the game records as done: opened doors, plus (Prime 2) translators already used. */
    var doneObjects: Set<Long> = emptySet()
    /** Rooms the in-game map points at with a hint / objective "?" (Prime 3 can show several). */
    var hints: List<HintLoc> = emptyList()
    /** Prime 3: per zone (MLVL id), each room's script layer bits (low word), for the ship's landing site. */
    var zoneLayers: Map<Long, IntArray> = emptyMap()

    fun isVisited(a: MapArea) = visited?.let { a.index < it.size && it[a.index] } ?: true
    /** Prime 2: which Aether is drawn (light and dark rooms overlap). Follows Samus's room unless the
     *  Light/Dark rail button picked the other one. */
    var darkWorld = false
        set(v) { if (v != field) { field = v; Themes.darkShown = v; onDarkChanged?.invoke() } }
    /** Repaints the other panel views (rings, rail) in the Dark Aether colours. */
    var onDarkChanged: (() -> Unit)? = null
    init { Themes.darkShown = false }
    fun isShown(a: MapArea): Boolean {
        if (a.hidden || a.dark != darkWorld) return false
        // Dark rooms have their own area indices, so a light twin's visited/mapped bit never reveals them; the
        // zone's Map Station flag is the light station's (below). A dark room shows once visited or mapped.
        if (a.visMode == 0) return true
        // Discovery not read yet for this world: show nothing but the current room (drawn
        // separately) rather than revealing the whole layout.
        if (visited == null) return false
        if (isVisited(a)) return true
        if (a.visMode != 1) return false
        if (mapStation && !a.dark) return true // Prime 2: a Map Station charts light Aether only
        val m = mapped ?: return false
        return a.index < m.size && m[a.index]
    }
    var follow = true
    /** Turn the map with Samus so she always faces up the screen (like a car navigator). */
    var rotateWithSamus = true
    var showLegend = false
    /** Room the user tapped (name shown under the current room), or null. */
    var selectedArea: MapArea? = null
    val cam = OrbitCamera()

    /** Samus's status for the HUD chips (null = not in Prime 1 / unreadable: chips hidden). */
    var player: PlayerStatus? = null

    /** Zones overview (World tapped while the whole zone is shown): zone nodes + elevator links. */
    var overview = false
    /** Showing a zone Samus is not in (no marker, "Back to Samus" chip). */
    var browsing = false
    /** The last World tap showed the whole zone (a second tap opens the overview). */
    var wholeWorldShown = false
    var zoneNodes: List<ZoneNode> = emptyList()
    var zoneLinks: List<ZoneLink> = emptyList()
    /** Zones with at least one visited room (elevator jumps only go there: no spoilers). */
    var knownZones: Set<Long> = emptySet()
    private val backChip = RectF()
    /** Elevator destination of the selected room when it can be opened (zone, area), else null. */
    private var selectedJump: Pair<Long, Int>? = null

    private val fillPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.FILL }
    private val linePaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE; strokeCap = Paint.Cap.ROUND }
    private val textPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { textSize = 36f; textAlign = Paint.Align.CENTER }
    private val subPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { textSize = 28f }
    private val small = Paint(Paint.ANTI_ALIAS_FLAG).apply { textSize = 20f }
    private val big = Paint(Paint.ANTI_ALIAS_FLAG).apply { textSize = 28f }
    private val hudIcon = iconPaint(2.6f)
    private val rr = RectF()
    /** Bounds of the selected-room label (tap inside closes it); empty when none is shown. */
    private val roomCard = RectF()

    private fun chip(canvas: Canvas, r: RectF, radius: Float, edge: Int) {
        val t = Themes.shown
        fillPaint.color = panelA(t, 238); canvas.drawRoundRect(r, radius, radius, fillPaint)
        linePaint.color = edge; linePaint.strokeWidth = 2f; canvas.drawRoundRect(r, radius, radius, linePaint)
    }

    /** Label for the tapped room, with a leader to a point that is really on the room
     *  (the centroid of a visible floor triangle nearest the room's on-screen middle). */
    private fun drawRoomLabel(canvas: Canvas, a: MapArea, state: String) {
        val t = Themes.shown
        if (!projectArea(a, cull = false)) { roomCard.setEmpty(); return }
        val mx = (projMinX + projMaxX) / 2; val my = (projMinY + projMaxY) / 2
        var ax = mx; var ay = my; var best = Float.MAX_VALUE
        var k = 0
        while (k < a.tris.size) {
            val i0 = a.tris[k].toInt(); val i1 = a.tris[k + 1].toInt(); val i2 = a.tris[k + 2].toInt(); k += 3
            if (!triVisible(i0, i1, i2)) continue
            val cx = (scr[i0 * 2] + scr[i1 * 2] + scr[i2 * 2]) / 3; val cy = (scr[i0 * 2 + 1] + scr[i1 * 2 + 1] + scr[i2 * 2 + 1]) / 3
            val d = (cx - mx) * (cx - mx) + (cy - my) * (cy - my)
            if (d < best) { best = d; ax = cx; ay = cy }
        }
        // (big/small are shared with the HUD, which resizes them: set every field used here)
        big.textSize = 28f; big.typeface = t.typeface; big.color = t.text
        small.textSize = 20f; small.typeface = t.typeface; small.color = t.selected
        small.letterSpacing = 0.08f; small.textAlign = Paint.Align.LEFT
        val w = max(big.measureText(a.name), small.measureText(state)) + 40f
        val h = if (state.isEmpty()) 58f else 84f
        // Up and to the right of the point; flip left near the tool column; keep clear of the top chips and rings.
        val right = ax + 70f + w < width - 150f
        val left = if (right) ax + 70f else ax - 70f - w
        val top = (ay - 70f - h / 2).coerceIn(130f, height - 380f - h)
        roomCard.set(left.coerceAtLeast(20f), top, left.coerceAtLeast(20f) + w, top + h)
        val ex = if (right) roomCard.left else roomCard.right
        val elbow = ax + (if (right) 30f else -30f)
        linePaint.color = t.selected; linePaint.strokeWidth = 2.5f
        canvas.drawLine(ax, ay, elbow, roomCard.centerY(), linePaint)
        canvas.drawLine(elbow, roomCard.centerY(), ex, roomCard.centerY(), linePaint)
        fillPaint.color = t.selected; canvas.drawCircle(ax, ay, 7f, fillPaint)
        fillPaint.color = t.panel; canvas.drawCircle(ax, ay, 2.5f, fillPaint)
        chip(canvas, roomCard, 12f, t.selected)
        canvas.drawText(a.name, roomCard.left + 20f, roomCard.top + 38f, big)
        if (state.isNotEmpty()) canvas.drawText(state, roomCard.left + 20f, roomCard.top + 68f, small)
        small.letterSpacing = 0f
    }

    // ---- HUD chips over the map: energy (top-left), place + heading (top centre), ammo (top-right) ----
    private fun drawHud(canvas: Canvas, w: MapWorld) {
        val t = Themes.shown
        val s = player
        if (s != null) {
            val slots = PlayerStatus.slots(w.game)
            val tanks = s.capacity(slots.energyTanks).coerceIn(0, 14)
            val full = min(tanks, s.health / 100)
            val energy = s.health - full * 100
            big.textSize = 46f; big.typeface = t.typeface; big.color = t.energyNum
            val num = "%02d".format(energy)
            val nw = big.measureText(num)
            val blockW = max(150f, tanks * 20f)
            rr.set(24f, 22f, 24f + 22f + nw + 16f + blockW + 24f, 98f)
            chip(canvas, rr, 38f, t.edge)
            canvas.drawText(num, rr.left + 22f, 76f, big)
            val bx = rr.left + 22f + nw + 16f
            fillPaint.color = t.energyNum
            for (i in 0 until tanks) {
                val x = bx + i * 20f
                fillPaint.style = if (i < full) Paint.Style.FILL else Paint.Style.STROKE; fillPaint.strokeWidth = 2f
                rr.set(x, 38f, x + 14f, 52f); canvas.drawRoundRect(rr, 3f, 3f, fillPaint)
            }
            fillPaint.style = Paint.Style.FILL
            val by = if (tanks > 0) 64f else 57f
            fillPaint.color = t.energyTrack; rr.set(bx, by, bx + blockW, by + 7f); canvas.drawRoundRect(rr, 3.5f, 3.5f, fillPaint)
            fillPaint.color = t.energyBar; rr.set(bx, by, bx + blockW * (energy.coerceIn(0, 99) / 99f), by + 7f)
            canvas.drawRoundRect(rr, 3.5f, 3.5f, fillPaint)

            // ammo chip: [icon] amount /capacity for missiles, then power bombs
            val parts = ArrayList<Int>(2)
            if (s.has(slots.missiles)) parts.add(slots.missiles)
            if (s.has(slots.powerBombs)) parts.add(slots.powerBombs)
            if (parts.isNotEmpty()) {
                small.textSize = 22f; small.typeface = t.typeface; small.color = t.dim
                big.color = t.text
                var cw = 18f
                for (p in parts) cw += 44f + big.measureText("${s.amount(p)}") + small.measureText("/${s.capacity(p)}") + 22f
                rr.set(width - 24f - cw, 22f, width - 24f, 98f)
                chip(canvas, rr, 38f, t.edge)
                var x = rr.left + 18f
                for (p in parts) {
                    if (p == slots.missiles) { hudIcon.color = t.missile; Icons.missile(canvas, hudIcon, x + 18f, 60f, 19f) }
                    else { hudIcon.color = t.powerBomb; Icons.powerBomb(canvas, hudIcon, x + 18f, 60f, 18f) }
                    x += 44f
                    val amt = "${s.amount(p)}"; canvas.drawText(amt, x, 76f, big); x += big.measureText(amt)
                    val cap = "/${s.capacity(p)}"; canvas.drawText(cap, x, 76f, small); x += small.measureText(cap) + 22f
                }
            }
        }
        // place, centred (overview: "Zones"; another zone: its name + Back to Samus)
        val cx = width / 2f
        small.textSize = 21f; small.typeface = t.typeface; small.color = t.dim; small.letterSpacing = 0.16f
        small.textAlign = Paint.Align.CENTER
        val caption = when {
            overview -> when (w.game) { 2 -> if (darkWorld) "DARK AETHER" else "AETHER"; 3 -> "SHIP TRAVEL"; else -> "TALLON IV" }
            browsing -> "VIEWING ZONE"
            else -> (if (darkWorld) w.darkName else w.name).uppercase() }
        canvas.drawText(caption, cx, 46f, small)
        small.letterSpacing = 0f; small.textAlign = Paint.Align.LEFT
        val room = when { overview -> "Zones"; browsing -> w.name; else -> currentArea?.name ?: "" }
        textPaint.typeface = t.typeface; textPaint.color = t.text; textPaint.textSize = 36f
        val maxW = width * 0.42f
        val rw = textPaint.measureText(room)
        if (rw > maxW) textPaint.textSize = 36f * maxW / rw
        canvas.drawText(room, cx, 86f, textPaint)
        if (!overview) drawHeadingTape(canvas, cx, 104f)
        if (browsing) {
            // "Back to Samus" chip under the heading strip (Planet view: no strip, so higher, clear of the nodes)
            big.textSize = 24f; big.typeface = t.typeface; big.color = t.accentInk
            val label = "Back to Samus"
            val bw = big.measureText(label) + 64f
            val top = if (overview) 100f else 148f
            backChip.set(cx - bw / 2, top, cx + bw / 2, top + 60f)
            fillPaint.color = ColorUtils.blendARGB(t.panel, t.accent, 0.18f)
            canvas.drawRoundRect(backChip, 30f, 30f, fillPaint)
            linePaint.color = t.accent; linePaint.strokeWidth = 2f
            canvas.drawRoundRect(backChip, 30f, 30f, linePaint)
            linePaint.strokeWidth = 3f
            val ax = backChip.left + 26f; val ay = backChip.centerY()
            canvas.drawLine(ax + 8f, ay - 9f, ax, ay, linePaint); canvas.drawLine(ax, ay, ax + 8f, ay + 9f, linePaint)
            canvas.drawText(label, backChip.left + 44f, ay + 9f, big)
        } else backChip.setEmpty()
    }

    // ---- Zones overview: discovered zones as nodes, found elevators as links ----
    private fun nodeXY(d: ZoneDef, out: FloatArray) { out[0] = width * d.fx; out[1] = height * d.fy }
    private val nodeR = 56f

    private fun zoneAt(x: Float, y: Float): ZoneNode? {
        for (n in zoneNodes) { nodeXY(n.def, tmp); if (hypot(x - tmp[0], y - tmp[1]) < nodeR + 24f) return n }
        return null
    }

    private fun drawOverview(canvas: Canvas) {
        val t = Themes.shown
        for (l in zoneLinks) {
            nodeXY(l.a, tmp); val ax = tmp[0]; val ay = tmp[1]
            nodeXY(l.b, tmp); val bx = tmp[0]; val by = tmp[1]
            val d = hypot(bx - ax, by - ay); if (d < 1f) continue
            val ux = (bx - ax) / d; val uy = (by - ay) / d
            linePaint.color = if (l.elevator) t.owned else t.edge; linePaint.strokeWidth = 3f
            linePaint.pathEffect = if (l.elevator) null else dashEffect
            canvas.drawLine(ax + ux * (nodeR + 6f), ay + uy * (nodeR + 6f), bx - ux * (nodeR + 6f), by - uy * (nodeR + 6f), linePaint)
            linePaint.pathEffect = null
            if (l.elevator) drawIcon(canvas, Kind.ELEVATOR, (ax + bx) / 2, (ay + by) / 2, 13f)
        }
        textPaint.typeface = t.typeface
        for (n in zoneNodes) {
            nodeXY(n.def, tmp); val x = tmp[0]; val y = tmp[1]
            if (n.home) { fillPaint.color = ColorUtils.setAlphaComponent(t.accent, 40); canvas.drawPath(hexagon(x, y, nodeR + 12f), fillPaint) }
            val hex = hexagon(x, y, nodeR)
            fillPaint.color = ColorUtils.blendARGB(t.panel, if (n.home) t.accent else t.owned, if (n.home) 0.22f else 0.18f)
            canvas.drawPath(hex, fillPaint)
            linePaint.color = if (n.home) t.accent else t.owned; linePaint.strokeWidth = if (n.home) 3f else 2f
            linePaint.strokeJoin = Paint.Join.ROUND
            canvas.drawPath(hex, linePaint)
            textPaint.color = if (n.home) t.accentInk else t.text; textPaint.textSize = 34f
            canvas.drawText("${n.explored}", x, y + 6f, textPaint)
            textPaint.color = t.dim; textPaint.textSize = 16f
            canvas.drawText(if (n.explored == 1) "ROOM" else "ROOMS", x, y + 28f, textPaint)
            textPaint.color = t.text; textPaint.textSize = 24f
            canvas.drawText(n.name, x, y + nodeR + 32f, textPaint)
            if (n.home) {
                textPaint.color = t.accent; textPaint.textSize = 17f
                canvas.drawText("YOU ARE HERE", x, y + nodeR + 56f, textPaint)
            }
            if (hints.any { it.zone == n.def.mlvl && it.dark == darkWorld }) drawHintIcon(canvas, x + nodeR * 0.8f, y - nodeR * 0.95f, 18f)
        }
        if (zoneNodes.isEmpty()) {
            textPaint.color = t.dim; textPaint.textSize = 28f
            canvas.drawText("No zones explored yet", width / 2f, height * 0.42f, textPaint)
        }
    }
    private val dashEffect = DashPathEffect(floatArrayOf(12f, 10f), 0f)
    private val hexPath = Path()

    /** Flat-topped hexagon with circumradius r (zone nodes on the Planet view). */
    private fun hexagon(x: Float, y: Float, r: Float): Path {
        hexPath.reset()
        for (i in 0 until 6) {
            val a = Math.toRadians(60.0 * i)
            val hx = x + r * cos(a).toFloat(); val hy = y + r * sin(a).toFloat()
            if (i == 0) hexPath.moveTo(hx, hy) else hexPath.lineTo(hx, hy)
        }
        hexPath.close(); return hexPath
    }

    private val compassLabels = arrayOf("N", "NE", "E", "SE", "S", "SW", "W", "NW")

    /** Heading strip under the room name: the camera's bearing (world +Y = N), ±60° shown. */
    private fun drawHeadingTape(canvas: Canvas, cx: Float, top: Float) {
        val t = Themes.shown
        val bearing = ((-cam.yawDeg) % 360f + 360f) % 360f
        val pxPerDeg = 210f / 60f
        linePaint.color = t.edge; linePaint.strokeWidth = 2f
        small.textSize = 16f; small.typeface = t.typeface; small.textAlign = Paint.Align.CENTER
        var d = (Math.floor((bearing - 60f) / 15.0) * 15).toInt()
        while (d <= bearing + 60f) {
            val x = cx + (d - bearing) * pxPerDeg
            val major = Math.floorMod(d, 45) == 0
            linePaint.color = if (major) t.dim else t.edge
            canvas.drawLine(x, top + 4f, x, top + (if (major) 14f else 10f), linePaint)
            if (major) {
                val lbl = compassLabels[Math.floorMod(d, 360) / 45]
                small.color = if (lbl == "N") t.text else t.dim
                canvas.drawText(lbl, x, top + 32f, small)
            }
            d += 15
        }
        small.textAlign = Paint.Align.LEFT
        fillPaint.color = t.accent
        arrow.reset(); arrow.moveTo(cx, top + 12f); arrow.lineTo(cx - 7f, top); arrow.lineTo(cx + 7f, top); arrow.close()
        canvas.drawPath(arrow, fillPaint)
    }

    private val playerPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.FILL }
    private val playerEdge = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE; strokeWidth = 1.5f; strokeJoin = Paint.Join.ROUND }

    // per-frame scratch
    private var buffersFor: MapWorld? = null
    private var scr = FloatArray(0)
    private var depth = FloatArray(0)
    private var segBuf = FloatArray(0)
    private val tmp = FloatArray(8)
    private val arrow = Path()
    private val drawOrder = ArrayList<MapArea>()
    private val farFirst = Comparator<MapArea> { p, q -> q.sortKey.compareTo(p.sortKey) }

    // ---- gestures: 1 finger orbits, 2 fingers pan + pinch zoom ----
    private var lastX = 0f; private var lastY = 0f; private var lastPointers = 0
    /** Rotate mode: the heading easing pauses until this time (Long.MAX_VALUE while a finger orbits the map,
     *  ORBIT_HOLD_MS after it lifts). */
    var manualYawUntil = 0L
    /** Finger travel since ACTION_DOWN: a one-finger drag orbits only past the touch slop (taps jitter). */
    private var dragDist = 0f
    private val touchSlop = android.view.ViewConfiguration.get(context).scaledTouchSlop.toFloat()
    private val scaleDetector = ScaleGestureDetector(context,
        object : ScaleGestureDetector.SimpleOnScaleGestureListener() {
            override fun onScale(d: ScaleGestureDetector): Boolean {
                cam.unitsAcross = (cam.unitsAcross / d.scaleFactor).coerceIn(20f, 4000f)
                wholeWorldShown = false
                invalidate(); return true
            }
        })
    private val tapDetector = GestureDetector(context, object : GestureDetector.SimpleOnGestureListener() {
        override fun onSingleTapConfirmed(e: MotionEvent): Boolean {
            // The chip also shows on the Planet view opened while browsing a zone.
            if (browsing && backChip.contains(e.x, e.y)) { PrimeMapController.backHome(); resetView(); return true }
            if (overview) {
                zoneAt(e.x, e.y)?.let { PrimeMapController.openZone(it.def.mlvl, -1) }
                invalidate(); return true
            }
            if (selectedArea != null && roomCard.contains(e.x, e.y)) {
                // Elevator label: open the zone at the other end; any other label: close it.
                val jump = selectedJump
                if (jump != null) PrimeMapController.openZone(jump.first, jump.second) else selectedArea = null
            } else selectedArea = areaAt(e.x, e.y)
            invalidate(); return true
        }

        override fun onDoubleTap(e: MotionEvent): Boolean {
            if (overview) return true
            PrimeMapController.backHome(); recenter(); return true
        }
    })

    override fun onTouchEvent(e: MotionEvent): Boolean {
        if (overview) { tapDetector.onTouchEvent(e); return true } // no orbit/pan/zoom on the overview
        scaleDetector.onTouchEvent(e)
        tapDetector.onTouchEvent(e)
        val n = e.pointerCount
        var fx = 0f; var fy = 0f
        for (i in 0 until n) { fx += e.getX(i); fy += e.getY(i) }
        fx /= n; fy /= n
        when (e.actionMasked) {
            MotionEvent.ACTION_MOVE -> if (n == lastPointers) {
                val dx = fx - lastX; val dy = fy - lastY
                wholeWorldShown = false
                if (n == 1) {
                    dragDist += abs(dx) + abs(dy)
                    if (dragDist > touchSlop) {
                        cam.yawDeg -= dx * 0.3f
                        if (dx != 0f) manualYawUntil = Long.MAX_VALUE
                        cam.pitchDeg = (cam.pitchDeg + dy * 0.25f).coerceIn(8f, 89.5f)
                    }
                } else {
                    follow = false
                    val k = cam.worldPerPixel(width, height)
                    val th = Math.toRadians(cam.yawDeg.toDouble())
                    val rX = cos(th).toFloat(); val rY = sin(th).toFloat()
                    val gX = -rY; val gY = rX // forward on the ground
                    cam.tx += (-rX * dx + gX * dy) * k
                    cam.ty += (-rY * dx + gY * dy) * k
                }
                if (abs(dx) + abs(dy) > 0) invalidate()
            }
        }
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN -> dragDist = 0f
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL ->
                if (manualYawUntil == Long.MAX_VALUE) manualYawUntil = System.currentTimeMillis() + ORBIT_HOLD_MS
        }
        lastX = fx; lastY = fy
        lastPointers = if (e.actionMasked == MotionEvent.ACTION_UP || e.actionMasked == MotionEvent.ACTION_POINTER_UP) -1 else n
        return true
    }

    private fun areaAt(x: Float, y: Float): MapArea? {
        if (world == null) return null
        for (k in drawOrder.indices.reversed()) {
            val a = drawOrder[k]
            if (!projectArea(a)) continue
            var t = 0
            while (t < a.tris.size) {
                val i0 = a.tris[t].toInt(); val i1 = a.tris[t + 1].toInt(); val i2 = a.tris[t + 2].toInt()
                t += 3
                if (!triVisible(i0, i1, i2)) continue
                if (inTriangle(x, y, scr[i0 * 2], scr[i0 * 2 + 1], scr[i1 * 2], scr[i1 * 2 + 1],
                        scr[i2 * 2], scr[i2 * 2 + 1])) return a
            }
        }
        return null
    }

    private fun inTriangle(px: Float, py: Float, ax: Float, ay: Float, bx: Float, by: Float, cx: Float, cy: Float): Boolean {
        val d1 = (px - bx) * (ay - by) - (ax - bx) * (py - by)
        val d2 = (px - cx) * (by - cy) - (bx - cx) * (py - cy)
        val d3 = (px - ax) * (cy - ay) - (cx - ax) * (py - ay)
        val neg = d1 < 0 || d2 < 0 || d3 < 0
        val pos = d1 > 0 || d2 > 0 || d3 > 0
        return !(neg && pos)
    }

    fun showWholeWorld() {
        val b = world?.bounds ?: return
        follow = false
        cam.tx = (b[0] + b[3]) / 2; cam.ty = (b[1] + b[4]) / 2; cam.tz = (b[2] + b[5]) / 2
        cam.unitsAcross = max(b[3] - b[0], b[4] - b[1]) * 0.95f
        wholeWorldShown = true
        invalidate()
    }

    /** Centre on one room of the shown zone and select it (after an elevator jump). */
    fun focusArea(a: MapArea) {
        follow = false; wholeWorldShown = false
        cam.tx = a.cx; cam.ty = a.cy; cam.tz = a.cz
        cam.unitsAcross = DEFAULT_ZOOM * 1.6f; cam.pitchDeg = DEFAULT_PITCH
        selectedArea = a
        invalidate()
    }

    /** Follow Samus again, keeping zoom and tilt (double tap). */
    fun recenter() {
        follow = true; wholeWorldShown = false; manualYawUntil = 0L; invalidate()
    }

    /** Default view: in-game zoom and tilt, centred on Samus (Follow and Rotate buttons, Back to Samus chip). */
    fun resetView() {
        cam.unitsAcross = DEFAULT_ZOOM; cam.pitchDeg = DEFAULT_PITCH; recenter()
    }


    private fun ensureBuffers(w: MapWorld) {
        if (buffersFor === w) return
        var maxV = 0; var maxT = 0; var maxS = 0
        for (a in w.areas) { maxV = max(maxV, a.vx.size); maxT = max(maxT, a.tris.size); maxS = max(maxS, a.segs.size) }
        scr = FloatArray(maxV * 2); depth = FloatArray(maxV)
        segBuf = FloatArray(maxS * 2)
        buffersFor = w
    }

    /** onDraw calls (the 3 s log reports and clears it). */
    var draws = 0

    /** The GL world layer under this view (null: everything is drawn on this Canvas). */
    var gl: PrimeMapGL? = null

    /** Frame time (ms, Choreographer) when refreshWorld already ran updateWorld for the redraw it asked for, and its
     *  result: onDraw in that same frame reuses it instead of moving the camera twice. */
    private var worldFreshAt = -1L
    private var worldReady = false
    /** overlayKey() of what the overlay last drew. */
    private var overlayDrawn = Long.MIN_VALUE
    /** GL frames handed over (the 3 s log reports and clears it). */
    var glFrames = 0

    /** The camera (follow, rotate), the room draw order and, with the GL layer, its frame for this display frame.
     *  False when no zone map is drawn (Samus's room not known yet after a zone change). */
    private fun updateWorld(w: MapWorld): Boolean {
        val t = Themes.shown
        val g = gl
        if (follow && !browsing && !hasPlayer && currentArea == null) {
            // Just after a zone change: her room isn't confirmed yet, and the camera still aims at the old zone.
            drawOrder.clear()
            if (g != null) { g.frame().apply { draw = false; bg = t.bg }; g.submit() }
            return false
        }
        ensureBuffers(w)
        if (follow && hasPlayer) {
            // Samus sits in the lower part of the screen (more map ahead of her): aim the camera a bit
            // ahead of her along its own ground forward (-sin yaw, cos yaw). /sin(pitch) undoes the tilt.
            val th = Math.toRadians(cam.yawDeg.toDouble())
            val ahead = FOLLOW_LOWER * cam.unitsAcross / max(sin(Math.toRadians(cam.pitchDeg.toDouble())).toFloat(), 0.5f)
            cam.tx = px - sin(th).toFloat() * ahead; cam.ty = py + cos(th).toFloat() * ahead; cam.tz = pz
        } else if (follow && !browsing) {
            // Marker still hidden (just after a load or an elevator ride): show the room the game says she is in.
            currentArea?.let { cam.tx = it.cx; cam.ty = it.cy; cam.tz = it.cz }
        }
        if (rotateWithSamus && hasPlayer && System.currentTimeMillis() >= manualYawUntil) {
            // Camera forward on the ground is (-sin yaw, cos yaw); point it along Samus's facing.
            val now = System.nanoTime()
            val dt = if (lastFrameNs == 0L) 0.016f else ((now - lastFrameNs) / 1e9f).coerceIn(0f, 0.1f)
            lastFrameNs = now
            val target = Math.toDegrees(atan2(-hx, hy).toDouble()).toFloat()
            val diff = ((target - cam.yawDeg) % 360f + 540f) % 360f - 180f
            cam.yawDeg += diff * (1f - exp(-dt / YAW_TAU))
            turning = abs(diff) > 0.05f
        } else { turning = false; lastFrameNs = 0L }
        cam.update(width, height)

        // Far-to-near so nearer translucent rooms layer on top.
        val cur = currentArea
        drawOrder.clear()
        for (a in w.areas) if (isShown(a) || (a === cur && a.dark == darkWorld)) {
            a.sortKey = cam.distTo(a.cx, a.cy, a.cz); drawOrder.add(a)
        }
        drawOrder.sortWith(farFirst)
        refreshDone(w)
        if (g != null) { fillGlFrame(g, w, t, cur, selectedIn(cur)); glFrames++ }
        return true
    }

    /** The selected room while it is drawn (shown, or Samus's own room). */
    private fun selectedIn(cur: MapArea?) = selectedArea?.takeIf { isShown(it) || it === cur }

    /** Per-frame redraw from the poll (Samus moved, the camera is turning, the current-room pulse). With the GL
     *  layer only the world layer is redrawn; this view (HUD, heading strip, labels) only when what it shows changed,
     *  so walking doesn't repaint and recomposite the whole panel every frame. Other changes call invalidate(). */
    fun refreshWorld() {
        if (gl == null) { invalidate(); return }
        val w = world
        val ready = w != null && !overview
        if (ready) worldReady = updateWorld(w!!)
        if (overlayKey() != overlayDrawn) {
            worldFreshAt = if (ready) android.view.animation.AnimationUtils.currentAnimationTimeMillis() else -1L
            invalidate()
        }
    }

    /** What the overlay shows, as a number: the heading strip (to 0.25 deg = under a pixel), HUD status, room and
     *  zone names, modes, theme, size. A shown room label follows the camera, so it always counts as changed. */
    private fun overlayKey(): Long {
        if (selectedArea != null && !overview) return System.nanoTime()
        var h = ((-cam.yawDeg) * 4f).roundToLong()
        h = h * 31 + System.identityHashCode(player)
        h = h * 31 + System.identityHashCode(currentArea)
        h = h * 31 + System.identityHashCode(world)
        h = h * 31 + System.identityHashCode(Themes.shown)
        h = h * 31 + ((if (browsing) 1 else 0) or (if (overview) 2 else 0) or (if (showLegend) 4 else 0) or
            (if (wholeWorldShown) 8 else 0) or (if (darkWorld) 16 else 0) or (if (rotateWithSamus) 32 else 0))
        h = h * 31 + width * 10000 + height
        h = h * 31 + status.hashCode()
        return h
    }

    override fun onDraw(canvas: Canvas) {
        draws++
        val t = Themes.shown
        val g = gl
        // With the GL layer, this view is transparent over the map (it keeps the overview and status opaque).
        if (g == null || world == null || overview) canvas.drawColor(t.bg)
        val w = world
        val fresh = worldFreshAt == drawingTime
        if (w == null) {
            drawOrder.clear(); roomCard.setEmpty()
            textPaint.typeface = t.typeface; textPaint.color = t.dim; textPaint.textSize = 36f
            canvas.drawText(status, width / 2f, height * 0.42f, textPaint)
            overlayDrawn = overlayKey()
            return
        }
        if (overview) { roomCard.setEmpty(); drawOverview(canvas); drawHud(canvas, w); overlayDrawn = overlayKey(); return }
        if (!(if (fresh) worldReady else updateWorld(w))) {
            roomCard.setEmpty(); drawHud(canvas, w); overlayDrawn = overlayKey(); return
        }
        val cur = currentArea
        val sel = selectedIn(cur)
        if (g == null) {
            // Rooms (far to near), the selected room's outline and the doors all go into one vertex batch, drawn in
            // that order (triangles blend in index order), so a frame is a few drawVertices calls instead of hundreds.
            for (a in drawOrder) drawArea(canvas, a, a === cur)
            if (sel != null && projectArea(sel)) strokeOutline(canvas, sel, t.selected, SEL_WIDTH)
            for (i in w.objects.indices) {
                val o = w.objects[i]
                if (o.kind.isDoor && doorShown(w, o)) drawDoorSlab(canvas, o, objDone[i])
            }
            flushBatch(canvas)
            // Icons (Canvas paths) over the doors.
            for (i in w.objects.indices) {
                val o = w.objects[i]
                if (!o.kind.isDoor && objShown(w, o)) drawObjectIcon(canvas, w, o, objDone[i])
            }
            for (i in hints.indices) if (hintAt(w, hints[i])) drawHintIcon(canvas, tmp[0], tmp[1], 22f)
            if (hasPlayer) drawPlayer(canvas)

            // Edge vignette: keeps the floating chips and rings readable over a fully explored map (the GL layer
            // draws its own).
            if (vignetteFor != width * 10000 + height || vignette == null) {
                vignetteFor = width * 10000 + height
                vignette = android.graphics.RadialGradient(width / 2f, height / 2f, hypot(width / 2f, height / 2f),
                    intArrayOf(Color.TRANSPARENT, Color.TRANSPARENT, Color.argb(VIGNETTE_ALPHA, 0, 0, 0)),
                    floatArrayOf(0f, VIGNETTE_START, 1f), android.graphics.Shader.TileMode.CLAMP)
            }
            vignettePaint.shader = vignette
            canvas.drawRect(0f, 0f, width.toFloat(), height.toFloat(), vignettePaint)
        }

        if (sel != null) {
            // Elevators open the zone at the other end, but only one you have been to (no spoilers).
            val dest = Zones.destOf(w.id, sel.index)?.takeIf { it.first in knownZones }
            selectedJump = dest
            val state = when {
                dest != null -> "TAP TO VIEW " + (Zones.byId(dest.first)?.name?.uppercase() ?: "ZONE")
                sel === cur -> "YOU ARE HERE"
                visited == null -> ""
                isVisited(sel) -> "EXPLORED"
                else -> "UNEXPLORED"
            }
            drawRoomLabel(canvas, sel, state)
        } else { roomCard.setEmpty(); selectedJump = null }
        if (showLegend) drawLegend(canvas)
        if (wholeWorldShown) drawHint(canvas, "Tap World again for Planet view")
        drawHud(canvas, w)
        overlayDrawn = overlayKey()
    }

    /** Hands the GL layer this frame's world layer: camera, rooms (far to near, off-screen ones dropped) with their
     *  styles, the selected outline, doors, icons, hint and marker, from the same rules as the Canvas renderer. */
    private fun fillGlFrame(g: PrimeMapGL, w: MapWorld, t: MapTheme, cur: MapArea?, sel: MapArea?) {
        val f = g.frame()
        val doors = w.doors
        val nd = min(doors.size, PrimeMapGL.MAX_DOORS)
        f.ensure(w.areas.size, nd)
        f.world = w; f.bg = t.bg; f.draw = true; f.vignette = true
        val c = f.cam
        c[0] = cam.cx; c[1] = cam.cy; c[2] = cam.cz; c[3] = cam.rx; c[4] = cam.ry; c[5] = cam.rz
        c[6] = cam.ux; c[7] = cam.uy; c[8] = cam.uz; c[9] = cam.fx; c[10] = cam.fy; c[11] = cam.fz
        c[12] = cam.focal; c[13] = cam.w2; c[14] = cam.h2; c[15] = cam.near
        val st = f.roomStyle
        f.nRooms = 0
        for (a in drawOrder) {
            if (roomBoxOffScreen(a)) continue
            val current = a === cur
            roomStyle(a, current, floorFade(a, current))
            val o = a.index * 16
            putRgba(st, o, sFill)
            val half = sWidth / 2f
            if (sGlow) {
                val glow = scaleA(sLine, GLOW_ALPHA)
                putRgba(st, o + 4, ColorUtils.compositeColors(sLine, glow)); putRgba(st, o + 8, glow)
                st[o + 13] = sWidth * GLOW_WIDTH / 2f
            } else {
                putRgba(st, o + 4, sLine); putRgba(st, o + 8, sLine and 0x00ffffff)
                st[o + 13] = half + FRINGE
            }
            st[o + 12] = half
            f.rooms[f.nRooms++] = a.index
        }
        f.sel = if (sel != null && !roomBoxOffScreen(sel)) sel.index else -1
        f.selColor = t.selected
        val dd = f.doorDyn
        for (s in 0 until nd) {
            val i = doors[s]; val o = w.objects[i]; val d = s * 8
            dd[d + 3] = 0f
            if (!doorShown(w, o)) continue
            val k = doorScale(o)
            if (k <= 0f) continue
            putRgba(dd, d, doorBase(o, objDone[i])); dd[d + 3] = k
            putRgba(dd, d + 4, doorEdgeOf(dShown))
        }
        f.nIcons = 0
        for (i in w.objects.indices) {
            val o = w.objects[i]
            if (o.kind.isDoor || !objShown(w, o) || !iconAt(w, o, objDone[i])) continue
            val cell = GLFrame.iconCell(o.kind)
            if (cell >= 0) f.addIcon(cell, tmp[0], tmp[1])
        }
        for (i in hints.indices) if (hintAt(w, hints[i])) f.addIcon(GLFrame.ICON_HINT, tmp[0], tmp[1] - GLFrame.HINT_CY + GLFrame.ICON_CY)
        f.marker = hasPlayer && buildMarker()
        if (f.marker) {
            updateMarkerColors(t)
            System.arraycopy(mk, 0, f.mk, 0, 21)
            for (fi in MARKER_FACES.indices) { f.mkVisible[fi] = markerFaceVisible(fi); f.mkColor[fi] = markerFaceColor(fi, t) }
            f.mkEdge = playerEdge.color
        }
        g.submit()
    }

    /** RGBA 0..1 of an ARGB colour into a[o..o+3]. */
    private fun putRgba(a: FloatArray, o: Int, c: Int) {
        a[o] = Color.red(c) / 255f; a[o + 1] = Color.green(c) / 255f; a[o + 2] = Color.blue(c) / 255f; a[o + 3] = Color.alpha(c) / 255f
    }

    /** doorSize, or 0 when any part of the slab may be behind the camera (drawDoorSlab skips those per corner). */
    private fun doorScale(o: MapObject): Float {
        val k = doorSize(o.xf)
        return if (k <= 0f || doorDepth - k * (DOOR_EXT[0] + DOOR_EXT[1] + DOOR_EXT[2]) <= cam.near) 0f else k
    }

    private fun drawHint(canvas: Canvas, s: String) = labelChip(canvas, s, width / 2f - labelWidth(s) / 2, height - 60f)

    private fun labelWidth(s: String): Float { big.textSize = 22f; return big.measureText(s) + 40f }

    /** A rounded text chip (hints, rail labels): left edge x, centred on cy. */
    private fun labelChip(canvas: Canvas, s: String, x: Float, cy: Float) {
        val t = Themes.shown
        big.textSize = 22f; big.typeface = t.typeface; big.color = t.text; big.textAlign = Paint.Align.LEFT
        rr.set(x, cy - 24f, x + labelWidth(s), cy + 24f)
        chip(canvas, rr, 24f, t.edge)
        canvas.drawText(s, x + 20f, cy + 8f, big)
    }

    private var vignette: android.graphics.Shader? = null
    private var vignetteFor = 0
    private val vignettePaint = Paint()

    /** True when the screen box (x0..x1, y0..y1) lies more than margin pixels outside the view. */
    private fun boxOffScreen(x0: Float, y0: Float, x1: Float, y1: Float, margin: Float) =
        x1 < -margin || y1 < -margin || x0 > width + margin || y0 > height + margin

    private fun offScreen(x: Float, y: Float, margin: Float) = boxOffScreen(x, y, x, y, margin)

    /** Margin for room culling: covers the widest outline glow. */
    private val roomMargin = 16f

    /** Screen box of the vertices in front of the camera, from the last projectArea. */
    private var projMinX = 0f; private var projMinY = 0f; private var projMaxX = 0f; private var projMaxY = 0f

    /** True when the room's world box is wholly in front of the camera and projects outside the view: then the
     *  room (inside that box) is off screen too, without projecting each of its vertices. */
    private fun roomBoxOffScreen(a: MapArea): Boolean {
        var x0 = Float.MAX_VALUE; var y0 = Float.MAX_VALUE; var x1 = -Float.MAX_VALUE; var y1 = -Float.MAX_VALUE
        val b = a.bb
        for (c in 0 until 8) {
            val d = cam.project(b[if (c and 1 == 0) 0 else 3], b[if (c and 2 == 0) 1 else 4], b[if (c and 4 == 0) 2 else 5], tmp, 0)
            if (d <= cam.near) return false // the box crosses the camera plane: decide per vertex
            x0 = min(x0, tmp[0]); x1 = max(x1, tmp[0]); y0 = min(y0, tmp[1]); y1 = max(y1, tmp[1])
        }
        return boxOffScreen(x0, y0, x1, y1, roomMargin)
    }

    /** Projects the area's vertices into scr/depth; false if none is in front of the camera or (cull) the room
     *  lies wholly outside the view. */
    private fun projectArea(a: MapArea, cull: Boolean = true): Boolean {
        if (cull && roomBoxOffScreen(a)) return false
        var anyVisible = false
        var minX = Float.MAX_VALUE; var minY = Float.MAX_VALUE; var maxX = -Float.MAX_VALUE; var maxY = -Float.MAX_VALUE
        for (i in a.vx.indices) {
            depth[i] = cam.project(a.vx[i], a.vy[i], a.vz[i], scr, i * 2)
            if (depth[i] > cam.near) {
                anyVisible = true
                val x = scr[i * 2]; val y = scr[i * 2 + 1]
                if (x < minX) minX = x
                if (x > maxX) maxX = x
                if (y < minY) minY = y
                if (y > maxY) maxY = y
            }
        }
        if (!anyVisible) return false
        projMinX = minX; projMinY = minY; projMaxX = maxX; projMaxY = maxY
        return !cull || !boxOffScreen(minX, minY, maxX, maxY, roomMargin)
    }

    private fun triVisible(i0: Int, i1: Int, i2: Int) =
        depth[i0] > cam.near && depth[i1] > cam.near && depth[i2] > cam.near

    /** Draws the outline of the area last passed to projectArea (over a soft glow if glowWidth > 0). */
    private fun strokeOutline(canvas: Canvas, a: MapArea, color: Int, width: Float, glow: Int = 0, glowWidth: Float = 0f) {
        var ns = 0
        var s = 0
        while (s < a.segs.size) {
            val p = a.segs[s]; val q = a.segs[s + 1]
            if (depth[p] > cam.near && depth[q] > cam.near) {
                val px = scr[p * 2]; val py = scr[p * 2 + 1]; val qx = scr[q * 2]; val qy = scr[q * 2 + 1]
                // Off-screen segments (both ends past the same edge) aren't queued.
                if (!boxOffScreen(min(px, qx), min(py, qy), max(px, qx), max(py, qy), roomMargin)) {
                    segBuf[ns++] = px; segBuf[ns++] = py; segBuf[ns++] = qx; segBuf[ns++] = qy
                }
            }
            s += 2
        }
        drawThickLines(canvas, segBuf, ns, color, width, glow, glowWidth)
    }

    // One vertex batch per frame for rooms, outlines and doors: every drawVertices call copies its arrays through
    // JNI and is a separate GPU draw, and a Chozo frame had ~300-400 of them (perf survey 2026-11-25). Indices are
    // 16-bit (Java shorts), so a batch stays below 32768 vertices and is drawn early when full.
    private val batchPos = FloatArray(BATCH_VERTS * 2)
    private val batchCol = IntArray(BATCH_VERTS)
    private val batchIdx = ShortArray(BATCH_INDICES)
    private var batchVerts = 0
    private var batchIndices = 0
    private val vertPaint = Paint() // opaque white, never recoloured: for drawVertices with per-vertex colours

    /** Makes room for nv more vertices and ni more indices, drawing what is queued first if they don't fit. */
    private fun reserve(canvas: Canvas, nv: Int, ni: Int) {
        if (batchVerts + nv > BATCH_VERTS || batchIndices + ni > BATCH_INDICES) flushBatch(canvas)
    }

    /** Draws the queued triangles (vertPaint: drawVertices multiplies the vertex colours by the paint's alpha). */
    private fun flushBatch(canvas: Canvas) {
        if (batchIndices > 0) canvas.drawVertices(Canvas.VertexMode.TRIANGLES, batchVerts * 2, batchPos, 0, null, 0,
            batchCol, 0, batchIdx, 0, batchIndices, vertPaint)
        batchVerts = 0; batchIndices = 0
    }

    // Thick lines as triangles. Canvas.drawLines with a width > 0 makes Skia build and stroke a Path for every
    // segment, every frame (75% of the render thread on a zoomed-out Chozo, build39 profile).
    private val lnOff = FloatArray(8)
    private val lnC = IntArray(8)
    private val lnCap = FloatArray(8)

    /** Queues count/4 segments (x0, y0, x1, y1 as for drawLines) of the given width. Each segment is a strip of
     *  quads across it: a solid core between two thin transparent-edged fringes (anti-aliasing), and is lengthened
     *  at both ends so corners join like the old round caps. With glowWidth > width the same strip also carries the
     *  glow (glow colour out to glowWidth, fading at its edge; the core is the line colour as it looked over the
     *  glow). */
    private fun drawThickLines(canvas: Canvas, pts: FloatArray, count: Int, color: Int, width: Float,
                               glow: Int = 0, glowWidth: Float = 0f) {
        val segs = count / 4
        if (segs == 0) return
        val half = width / 2f; val fe = FRINGE
        // End caps (lnCap): the core and its fringe reach half its width past each end, the glow half the glow's
        // width (so the core never pokes out past a room's corners).
        val nOff: Int
        if (glowWidth > width) {
            val g = glowWidth / 2f
            val core = ColorUtils.compositeColors(color, glow) // the core as it looked drawn over the glow
            val clear = glow and 0x00ffffff
            nOff = 8
            lnOff[0] = -g - fe; lnOff[1] = -g; lnOff[2] = -half - fe; lnOff[3] = -half
            lnOff[4] = half; lnOff[5] = half + fe; lnOff[6] = g; lnOff[7] = g + fe
            lnC[0] = clear; lnC[1] = glow; lnC[2] = glow; lnC[3] = core
            lnC[4] = core; lnC[5] = glow; lnC[6] = glow; lnC[7] = clear
            lnCap[0] = g; lnCap[1] = g; lnCap[6] = g; lnCap[7] = g
            for (k in 2..5) lnCap[k] = half
        } else {
            val clear = color and 0x00ffffff
            nOff = 4
            lnOff[0] = -half - fe; lnOff[1] = -half; lnOff[2] = half; lnOff[3] = half + fe
            lnC[0] = clear; lnC[1] = color; lnC[2] = color; lnC[3] = clear
            for (k in 0..3) lnCap[k] = half
        }
        val vps = nOff * 2 // vertices per segment
        val ips = (nOff - 1) * 6 // indices per segment
        for (sIdx in 0 until segs) {
            reserve(canvas, vps, ips)
            val o = sIdx * 4
            val x0 = pts[o]; val y0 = pts[o + 1]; val x1 = pts[o + 2]; val y1 = pts[o + 3]
            var dx = x1 - x0; var dy = y1 - y0
            val len = sqrt(dx * dx + dy * dy) // screen pixels: no overflow, so no need for hypot's slower path
            if (len < 1e-3f) { dx = 1f; dy = 0f } else { dx /= len; dy /= len }
            val nx = -dy; val ny = dx
            val v = batchVerts
            for (k in 0 until nOff) {
                val off = lnOff[k]; val c = lnCap[k]
                batchPos[(v + k) * 2] = x0 - dx * c + nx * off; batchPos[(v + k) * 2 + 1] = y0 - dy * c + ny * off
                batchPos[(v + nOff + k) * 2] = x1 + dx * c + nx * off; batchPos[(v + nOff + k) * 2 + 1] = y1 + dy * c + ny * off
                batchCol[v + k] = lnC[k]; batchCol[v + nOff + k] = lnC[k]
            }
            var ii = batchIndices
            for (k in 0 until nOff - 1) {
                val e = v + nOff + k
                batchIdx[ii++] = (v + k).toShort(); batchIdx[ii++] = (v + k + 1).toShort(); batchIdx[ii++] = (e + 1).toShort()
                batchIdx[ii++] = (v + k).toShort(); batchIdx[ii++] = (e + 1).toShort(); batchIdx[ii++] = e.toShort()
            }
            batchVerts = v + vps; batchIndices = ii
        }
    }

    private fun scaleA(c: Int, f: Float) = ColorUtils.setAlphaComponent(c, (Color.alpha(c) * f).toInt().coerceIn(0, 255))

    /** Vertical distance from Samus fades other floors (1 = her floor, down to 0.4). */
    private fun floorFade(a: MapArea, current: Boolean): Float {
        val dz = if (hasPlayer && !current) max(0f, max(a.bb[2] - pz, pz - a.bb[5])) else 0f
        return (1f - dz / 80f).coerceIn(0.4f, 1f)
    }

    // A room's style (theme colours), set by roomStyle: fill, outline colour and width, glow under the outline.
    private var sFill = 0; private var sLine = 0; private var sWidth = 0f; private var sGlow = false

    /** The current room pulses curA <-> curB like the in-game map; explored rooms get a soft glow under their
     *  outline; map-station-only rooms are faint. k = floorFade. */
    private fun roomStyle(a: MapArea, current: Boolean, k: Float) {
        val th = Themes.shown
        when {
            current -> {
                val p = ((sin(System.currentTimeMillis() % 1400L / 1400.0 * 2 * Math.PI) + 1) / 2).toFloat()
                sFill = ColorUtils.blendARGB(th.curA, th.curB, p)
                sLine = th.curLine; sWidth = 2.6f; sGlow = true
            }
            !isVisited(a) -> {
                sFill = scaleA(th.mapFill, k); sLine = scaleA(th.mapLine, k); sWidth = 1.5f; sGlow = false
            }
            else -> {
                sFill = scaleA(th.expFill, k); sLine = scaleA(th.expLine, 0.95f * k); sWidth = 2f; sGlow = true
            }
        }
    }

    private fun drawArea(canvas: Canvas, a: MapArea, current: Boolean) {
        if (!projectArea(a)) return
        val n = a.vx.size
        val k = floorFade(a, current)
        roomStyle(a, current, k)
        val fill = sFill; val line = sLine; val lineWidth = sWidth; val glow = sGlow
        if (n <= BATCH_VERTS) {
            // The visible triangles' indices go straight into the batch; the vertices follow if any triangle does.
            reserve(canvas, n, a.tris.size)
            val base = batchVerts
            var ii = batchIndices
            var t = 0
            while (t < a.tris.size) {
                val i0 = a.tris[t].toInt(); val i1 = a.tris[t + 1].toInt(); val i2 = a.tris[t + 2].toInt()
                if (triVisible(i0, i1, i2)) {
                    batchIdx[ii++] = (base + i0).toShort(); batchIdx[ii++] = (base + i1).toShort(); batchIdx[ii++] = (base + i2).toShort()
                }
                t += 3
            }
            if (ii > batchIndices) {
                System.arraycopy(scr, 0, batchPos, base * 2, n * 2)
                java.util.Arrays.fill(batchCol, base, base + n, fill)
                batchVerts = base + n; batchIndices = ii
            }
        }
        if (glow) strokeOutline(canvas, a, line, lineWidth, scaleA(line, GLOW_ALPHA), lineWidth * GLOW_WIDTH)
        else strokeOutline(canvas, a, line, lineWidth)
    }

    // Which map objects are done (opened doors, used translators), per index into world.objects: rebuilt only
    // when the done set or the world changes (a Set<Long> lookup per door per frame boxed every id).
    private var objDone = BooleanArray(0)
    private var objDoneFor: Set<Long>? = null
    private var objDoneWorld: MapWorld? = null
    private fun refreshDone(w: MapWorld) {
        if (objDoneFor === doneObjects && objDoneWorld === w) return
        objDoneFor = doneObjects; objDoneWorld = w
        objDone = BooleanArray(w.objects.size) { i -> w.objects[i].eids.any { it in doneObjects } }
    }

    /** A map object is drawn when one of its rooms is. */
    private fun objShown(w: MapWorld, o: MapObject) = o.areas.any { it < w.areas.size && isShown(w.areas[it]) }

    /** Doors: Prime 3's map draws a room's doors only once Samus has been in it (rooms known from a Map Station show
     *  as outlines with no doors; in-game screenshot 2026-11-26). Its icons (S, M, landing sites) still show. */
    private fun doorShown(w: MapWorld, o: MapObject) = objShown(w, o) &&
        (w.game != 3 || o.areas.any { it < w.areas.size && isVisited(w.areas[it]) })

    /** A map icon (elevator, save station, ...): not doors, which go into the vertex batch (drawDoorSlab). */
    /** Whether a map icon is drawn, and where (screen x, y into tmp[0], tmp[1]). */
    private fun iconAt(w: MapWorld, o: MapObject, done: Boolean): Boolean {
        if (o.kind == Kind.OTHER) return false
        if (o.kind == Kind.TRANSLATOR && done) return false // used: the in-game map drops it
        if (o.kind == Kind.LANDING && w.game == 3 && !shipLanded(w, o)) return false
        // Prime 2 shows a room's icons only once Samus has been in it (Map Station rooms come without them).
        if (prime2 && o.areas.none { it < w.areas.size && isVisited(w.areas[it]) }) return false
        return cam.project(o.xf[3], o.xf[7], o.xf[11], tmp, 0) > cam.near && !offScreen(tmp[0], tmp[1], 40f)
    }

    /** Prime 3: the gunship is parked at landing site o (its room's "Ship Landed" layer is on). */
    private fun shipLanded(w: MapWorld, o: MapObject): Boolean {
        val bits = zoneLayers[w.id] ?: return false
        for (i in o.areas) {
            val layer = w.areas.getOrNull(i)?.shipLayer ?: continue
            if (layer in 0..31 && i < bits.size && (bits[i] ushr layer) and 1 == 1) return true
        }
        return false
    }

    private fun drawObjectIcon(canvas: Canvas, w: MapWorld, o: MapObject, done: Boolean) {
        if (iconAt(w, o, done)) drawIcon(canvas, o.kind, tmp[0], tmp[1], 20f)
    }

    /** Hint h's "?" over its room in w: true with the ring centre in tmp[0], tmp[1]. */
    private fun hintAt(w: MapWorld, h: HintLoc): Boolean {
        if (h.zone != w.id || h.dark != darkWorld) return false
        val a = w.areas.getOrNull(h.area) ?: return false
        // Like the in-game map: the "?" floats above the room, its pointer touching the top of its drawn shape.
        val p = a.hintAnchor
        if (cam.project(p[0], p[1], p[2], tmp, 0) <= cam.near) return false
        tmp[1] -= 30f
        return true
    }

    private val slab = FloatArray(16)
    private val slabDepth = FloatArray(8)
    // One door's visible faces as triangles (at most 3 faces x 4 corners) and their edges, queued in the frame's
    // vertex batch (no Paths: Skia re-tessellated every Path each frame).
    private val doorEdges = FloatArray(48)

    /** The kind a door is drawn as (doorBase): Prime 2 opened blast-shield doors become plain blue doors. */
    private var dShown = Kind.DOOR_BLUE

    /** A door's colour. Opened doors: Prime 1 draws them green, Prime 2 blue (a broken blast shield leaves a
     *  plain door). Beam doors (Wave/Ice/Plasma, Dark/Light/Annihilator) need their beam every time, so they keep
     *  their colour. Sets dShown (its edge colour comes from doorEdgeOf(dShown)). */
    private fun doorBase(o: MapObject, done: Boolean): Int {
        val opened = done && o.kind !in BEAM_DOORS
        // Prime 3: a shot-off missile shield is assumed to leave a Power Beam door, as in Prime 2 (check in game).
        dShown = when {
            opened && prime2 -> Kind.DOOR_BLUE
            opened && o.kind == Kind.KEY3_RED -> Kind.DOOR3_POWER
            else -> o.kind
        }
        return if (opened && world?.game == 1) OPENED_DOOR else dShown.color
    }

    /** Depth of the door centre from the last doorSize call. */
    private var doorDepth = 0f

    /** A door slab's size factor: 1, or more (up to 4) so its width stays at least ~9 px on screen; 0 when its
     *  centre is behind the camera. Leaves the centre's depth in doorDepth. */
    private fun doorSize(m: FloatArray): Float {
        doorDepth = cam.project(m[3], m[7], m[11], tmp, 0)
        if (doorDepth <= cam.near) return 0f
        val ey = DOOR_EXT[1]
        cam.project(m[3] + m[1] * ey, m[7] + m[5] * ey, m[11] + m[9] * ey, tmp, 2)
        val ddx = tmp[2] - tmp[0]; val ddy = tmp[3] - tmp[1]
        val pxLen = sqrt(ddx * ddx + ddy * ddy)
        return if (pxLen < 9f) min(4f, 9f / max(pxLen, 0.5f)) else 1f
    }

    private fun drawDoorSlab(canvas: Canvas, o: MapObject, done: Boolean) {
        val m = o.xf
        // local X = door normal (thin), local Y = width, local Z = height
        val k = doorSize(m)
        if (k <= 0f) return
        val ex = DOOR_EXT[0] * k; val ey = DOOR_EXT[1] * k; val ez = DOOR_EXT[2] * k
        var i = 0
        for (sx in 0..1) for (sy in 0..1) for (sz in 0..1) {
            val a = if (sx == 0) -ex else ex; val b = if (sy == 0) -ey else ey; val c = if (sz == 0) -ez else ez
            slabDepth[i] = cam.project(
                m[3] + m[0] * a + m[1] * b + m[2] * c,
                m[7] + m[4] * a + m[5] * b + m[6] * c,
                m[11] + m[8] * a + m[9] * b + m[10] * c, slab, i * 2)
            if (slabDepth[i] <= cam.near) return
            i++
        }
        var x0 = slab[0]; var y0 = slab[1]; var x1 = x0; var y1 = y0
        for (c in 1 until 8) {
            x0 = min(x0, slab[c * 2]); x1 = max(x1, slab[c * 2]); y0 = min(y0, slab[c * 2 + 1]); y1 = max(y1, slab[c * 2 + 1])
        }
        if (boxOffScreen(x0, y0, x1, y1, 4f)) return // 4 px: the edge lines
        // The slab is convex and opaque: draw only the faces turned toward the camera (they never overlap).
        // Face f's outward normal is +-(local axis f/2); its plane passes through centre +- extent * axis.
        val base = doorBase(o, done)
        val shown = dShown
        reserve(canvas, 12, 18)
        var nv = batchVerts; var ni = batchIndices; var ne = 0
        for (f in 0 until 6) {
            val ax = f / 2; val sgn = if (f % 2 == 0) -1f else 1f
            val e = sgn * when (ax) { 0 -> ex; 1 -> ey; else -> ez }
            val nx = m[ax] * sgn; val ny = m[4 + ax] * sgn; val nz = m[8 + ax] * sgn
            val qx = m[3] + m[ax] * e; val qy = m[7] + m[4 + ax] * e; val qz = m[11] + m[8 + ax] * e
            if (nx * (cam.cx - qx) + ny * (cam.cy - qy) + nz * (cam.cz - qz) <= 0f) continue
            val sh = DOOR_SHADE[f]
            val col = Color.rgb(
                (Color.red(base) * sh).toInt().coerceIn(0, 255),
                (Color.green(base) * sh).toInt().coerceIn(0, 255),
                (Color.blue(base) * sh).toInt().coerceIn(0, 255))
            val q = DOOR_FACES[f]
            val v0 = nv
            for (k in 0..3) {
                batchPos[nv * 2] = slab[q[k] * 2]; batchPos[nv * 2 + 1] = slab[q[k] * 2 + 1]
                batchCol[nv] = col; nv++
                val k2 = (k + 1) % 4
                doorEdges[ne++] = slab[q[k] * 2]; doorEdges[ne++] = slab[q[k] * 2 + 1]
                doorEdges[ne++] = slab[q[k2] * 2]; doorEdges[ne++] = slab[q[k2] * 2 + 1]
            }
            batchIdx[ni++] = v0.toShort(); batchIdx[ni++] = (v0 + 1).toShort(); batchIdx[ni++] = (v0 + 2).toShort()
            batchIdx[ni++] = v0.toShort(); batchIdx[ni++] = (v0 + 2).toShort(); batchIdx[ni++] = (v0 + 3).toShort()
        }
        if (ni == batchIndices) return
        batchVerts = nv; batchIndices = ni
        drawThickLines(canvas, doorEdges, ne, doorEdgeOf(shown), 1.2f)
    }

    private val icons = IconPainter()
    private fun drawIcon(canvas: Canvas, kind: Kind, x: Float, y: Float, r: Float) = icons.icon(canvas, kind, x, y, r)
    private fun drawHintIcon(canvas: Canvas, x: Float, y: Float, r: Float) = icons.hint(canvas, x, y, r)

    // ---- Samus marker: a 3D wedge like the in-game map's (long low arrowhead, raised ridge at the
    // back, red tip). Built in world space and projected with the map camera, so it turns and tilts
    // with the view. Sized from the zoom so it keeps the same on-screen size.
    private val mk = FloatArray(7 * 3)   // 0 tip, 1 back-left, 2 back-right, 3 ridge, 4..6 red cap
    private val mkScr = FloatArray(7 * 2)
    // Face shades of the theme's marker colour (same shading as the original green marker).
    private val markerColors = IntArray(4)
    private var markerFor: MapTheme? = null

    private fun updateMarkerColors(t: MapTheme) {
        if (markerFor === t) return
        markerFor = t
        markerColors[0] = ColorUtils.blendARGB(t.marker, Color.WHITE, 0.12f)
        markerColors[1] = shade(t.marker, 0.55f); markerColors[2] = shade(t.marker, 0.3f); markerColors[3] = shade(t.marker, 0.78f)
        playerPaint.color = t.marker; playerEdge.color = shade(t.marker, 0.85f)
    }

    private fun setMk(i: Int, f: Float, r: Float, u: Float) {
        // f along facing, r to Samus's right, u up
        mk[i * 3] = px + hx * f + hy * r
        mk[i * 3 + 1] = py + hy * f - hx * r
        mk[i * 3 + 2] = pz + u
    }

    /** Outward normal of face (a,b,c) dotted with the direction to the camera; > 0 = facing us. */
    private fun faceTowardCamera(a: Int, b: Int, c: Int): Boolean {
        val ax = mk[a * 3]; val ay = mk[a * 3 + 1]; val az = mk[a * 3 + 2]
        val ux = mk[b * 3] - ax; val uy = mk[b * 3 + 1] - ay; val uz = mk[b * 3 + 2] - az
        val vx = mk[c * 3] - ax; val vy = mk[c * 3 + 1] - ay; val vz = mk[c * 3 + 2] - az
        val nx = uy * vz - uz * vy; val ny = uz * vx - ux * vz; val nz = ux * vy - uy * vx
        return nx * (cam.cx - ax) + ny * (cam.cy - ay) + nz * (cam.cz - az) > 0f
    }

    private fun fillTri(canvas: Canvas, a: Int, b: Int, c: Int, color: Int) {
        arrow.reset()
        arrow.moveTo(mkScr[a * 2], mkScr[a * 2 + 1])
        arrow.lineTo(mkScr[b * 2], mkScr[b * 2 + 1])
        arrow.lineTo(mkScr[c * 2], mkScr[c * 2 + 1])
        arrow.close()
        fillPaint.color = color
        canvas.drawPath(arrow, fillPaint)
        canvas.drawPath(arrow, playerEdge)
    }

    /** Builds the marker's 7 points (mk, mkScr); false when one is behind the camera (not drawn). */
    private fun buildMarker(): Boolean {
        val len = cam.unitsAcross * MARKER_SIZE
        val w = len * 0.34f; val h = len * 0.26f
        setMk(0, len * 0.62f, 0f, 0f)        // tip
        setMk(1, -len * 0.38f, -w, 0f)       // back left
        setMk(2, -len * 0.38f, w, 0f)        // back right
        setMk(3, -len * 0.22f, 0f, h)        // ridge
        val t = 0.3f                          // red cap: first 30% from the tip
        for (i in 0 until 3) for (c in 0 until 3) // points 4-6: 30% of the way from the tip to points 1-3
            mk[(4 + i) * 3 + c] = mk[c] + (mk[(i + 1) * 3 + c] - mk[c]) * t
        for (i in 0 until 7) if (cam.project(mk[i * 3], mk[i * 3 + 1], mk[i * 3 + 2], mkScr, i * 2) <= cam.near) return false
        return true
    }

    private fun drawPlayer(canvas: Canvas) {
        val th = Themes.shown
        updateMarkerColors(th)
        if (!buildMarker()) return
        // Convex solid: drawing only the faces that point at the camera needs no sorting.
        for (f in MARKER_FACES.indices) {
            val q = MARKER_FACES[f]
            if (markerFaceVisible(f)) fillTri(canvas, q[0], q[1], q[2], markerFaceColor(f, th))
        }
    }

    /** Marker face f (MARKER_FACES) faces the camera; a red tip piece goes with its side (left or right). */
    private fun markerFaceVisible(f: Int): Boolean {
        val side = MARKER_FACES[if (f < 4) f else f - 4]
        return faceTowardCamera(side[0], side[1], side[2])
    }

    private fun markerFaceColor(f: Int, th: MapTheme) = when (f) {
        4 -> th.markerTip
        5 -> shade(th.markerTip, 0.38f)
        else -> markerColors[f]
    }

    // ---- legend: one row = label + how to draw its swatch at (x, y) ----
    private class LegendRow(val text: String, val draw: (Canvas, Float, Float) -> Unit)

    private fun swatch(canvas: Canvas, x: Float, y: Float, halfH: Float, fill: Int, stroke: Int, strokeW: Float) {
        fillPaint.color = fill; canvas.drawRect(x - 16f, y - halfH, x + 16f, y + halfH, fillPaint)
        linePaint.color = stroke; linePaint.strokeWidth = strokeW
        canvas.drawRect(x - 16f, y - halfH, x + 16f, y + halfH, linePaint)
    }

    private val doorEdge = Color.argb(160, 0, 0, 0)
    /** Black (Dark Beam) doors get a light edge, like the grey frame of the in-game Key swatch. */
    private val darkDoorEdge = Color.argb(200, 150, 150, 160)
    private fun doorEdgeOf(k: Kind) = if (k == Kind.DOOR_DARK) darkDoorEdge else doorEdge
    // Same rows as the in-game Key/Legend: a door type's weapon is "???" until Samus has it.
    // powerup -1 = always named.
    private class DoorRow(val kind: Kind, val name: String, val powerup: Int)
    private val doorRows1 = listOf(
        DoorRow(Kind.DOOR_BLUE, "Any Beam", -1), DoorRow(Kind.DOOR_PURPLE, "Wave Beam", 2),
        DoorRow(Kind.DOOR_WHITE, "Ice Beam", 1), DoorRow(Kind.DOOR_RED, "Plasma Beam", 3),
        DoorRow(Kind.DOOR_SHIELD, "Missile", PlayerStatus.MISSILES))
    // Prime 2 CPlayerState slots: 1 Dark Beam, 2 Light Beam, 3 Annihilator, 44 Missile, 4 Super Missile,
    // 26 Seeker Launcher, 43 Power Bomb.
    private val doorRows2 = listOf(Kind.DOOR_BLUE to -1, Kind.DOOR_DARK to 1, Kind.DOOR_LIGHT to 2,
        Kind.DOOR_ANNIHILATOR to 3, Kind.DOOR_MISSILE to PlayerStatus.MISSILES_MP2, Kind.DOOR_SUPER_MISSILE to 4,
        Kind.DOOR_SEEKER to 26, Kind.DOOR_POWER_BOMB to PlayerStatus.POWER_BOMBS_MP2).map { (k, slot) -> DoorRow(k, k.label, slot) }
    // Prime 3's Key: Power Beam Door, Missile Door (named once missiles are owned, slot 4, like the in-game Key), then
    // five colours that read "???" (UNKNOWN_SLOT is never owned) until their MAPA types are matched in game.
    private val doorRows3 = listOf(DoorRow(Kind.DOOR3_POWER, Kind.DOOR3_POWER.label, -1),
        DoorRow(Kind.KEY3_RED, Kind.KEY3_RED.label, 4)) +
        listOf(Kind.KEY3_WHITE, Kind.KEY3_ORANGE, Kind.KEY3_YELLOW, Kind.KEY3_PURPLE, Kind.KEY3_GREEN)
            .map { DoorRow(it, "???", PlayerStatus.UNKNOWN_SLOT) }
    /** Prime 1 only: the green "Opened" door (Prime 2 keeps door colours). */
    private fun legendRowsOf(doors: List<DoorRow>, icons: List<Kind>, prime1: Boolean,
                             hint: String = "Hint"): List<LegendRow> {
        val rows = ArrayList<LegendRow>()
        for (d in doors) rows += LegendRow(d.name) { c, x, y -> swatch(c, x, y, 16f, d.kind.color, doorEdgeOf(d.kind), 1.5f) }
        if (prime1) rows += LegendRow("Opened") { c, x, y -> swatch(c, x, y, 16f, OPENED_DOOR, doorEdge, 1.5f) }
        for (k in icons) rows += LegendRow(k.label) { c, x, y -> drawIcon(c, k, x, y, 16f) }
        rows += LegendRow(hint) { c, x, y -> drawHintIcon(c, x, y - 3f, 13f) }
        return rows
    }
    private val legendRows1 = legendRowsOf(doorRows1, listOf(Kind.ELEVATOR, Kind.MISSILE, Kind.SAVE), true)
    // Prime 2's Key lists Elevator, Translator, Portal, Ammo Recharge, Save Station and Hint.
    private val legendRows2 = legendRowsOf(doorRows2,
        listOf(Kind.ELEVATOR, Kind.TRANSLATOR, Kind.PORTAL, Kind.AMMO, Kind.SAVE), false)
    // Prime 3's Key lists Save Station, Map Station, Objective and Landing Site.
    private val legendRows3 = legendRowsOf(doorRows3, listOf(Kind.SAVE, Kind.MAP_STATION), false, "Objective") +
        LegendRow(Kind.LANDING.label) { c, x, y -> drawIcon(c, Kind.LANDING, x, y, 16f) }
    val prime2 get() = world?.game == 2
    private val doorRows get() = when (world?.game) { 2 -> doorRows2; 3 -> doorRows3; else -> doorRows1 }
    private val legendRows get() = when (world?.game) { 2 -> legendRows2; 3 -> legendRows3; else -> legendRows1 }

    private fun legendText(i: Int): String {
        val d = doorRows.getOrNull(i) ?: return legendRows[i].text
        return if (d.powerup < 0 || player?.has(d.powerup) == true) d.name else "???"
    }

    // Below the energy chip and above the visor ring (its label sits at y 720): Prime 2's longer list gets
    // tighter rows.
    private val legendBox = RectF()

    private fun drawLegend(canvas: Canvas) {
        val t = Themes.shown
        val rows = legendRows
        val legendLineH = min(40f, (700f - 122f - 20f - 112f) / rows.size)
        legendBox.set(24f, 122f, 404f, 122f + 20f + rows.size * legendLineH + 112f)
        chip(canvas, legendBox, 16f, t.edge)
        subPaint.color = t.text; subPaint.typeface = t.typeface; subPaint.textSize = 26f
        subPaint.textAlign = Paint.Align.LEFT
        var y = legendBox.top + 10f + legendLineH / 2
        for ((i, row) in rows.withIndex()) {
            row.draw(canvas, legendBox.left + 40f, y)
            canvas.drawText(legendText(i), legendBox.left + 80f, y + 10f, subPaint)
            y += legendLineH
        }
        // Touch gestures, under a divider.
        y += 2f
        linePaint.color = t.edge; linePaint.strokeWidth = 1.5f
        canvas.drawLine(legendBox.left + 20f, y - 14f, legendBox.right - 20f, y - 14f, linePaint)
        subPaint.textSize = 20f
        for ((g, what) in listOf("Drag" to "orbit", "Pinch" to "zoom", "Two fingers" to "move", "Double-tap" to "back to Samus")) {
            subPaint.color = t.text; canvas.drawText(g, legendBox.left + 24f, y + 6f, subPaint)
            subPaint.color = t.dim; canvas.drawText(what, legendBox.left + 170f, y + 6f, subPaint)
            y += 25f
        }
        drawRailLabels(canvas)
    }

    /** With the legend open, name each tool-rail button (the rail sits at the right edge, see ToolRailView). */
    private fun drawRailLabels(canvas: Canvas) {
        val t = Themes.shown
        val labels = listOf("Center on Samus", "Zone view · tap again: Planet view",
            "Rotate with Samus: " + (if (rotateWithSamus) "On" else "Off"), "Legend") +
            (if (prime2) listOf("Showing: " + if (darkWorld) "Dark Aether" else "Light Aether") else emptyList())
        val right = width - RAIL_RIGHT - ToolRailView.SIZE - 14f
        for ((i, s) in labels.withIndex())
            labelChip(canvas, s, right - labelWidth(s), RAIL_TOP + ToolRailView.buttonTop(i, prime2) + ToolRailView.SIZE / 2)
    }
}

/** Beam or visor selector: a quarter-ring of 4 wedges in a bottom corner (visors left, beams right).
 *  Wedge k = PrimeHack hotkey slot k, so Combat and Power (slot 0) are both the bottom wedge and mirror
 *  each other. Touches outside the ring fall through to the map. Items not found yet show only a lock. */
class RingPadView(context: Context, private val visor: Boolean) : View(context) {
    var status: PlayerStatus? = null
        set(v) { if (v !== field) { field = v; invalidate() } }
    /** 1 = Prime 1, 2 = Prime 2: which beams and visors the wedges hold. */
    var game = 1
        set(v) { if (v != field) { field = v; invalidate() } }

    /** powerup = CPlayerState slot (owned check); id = beam/visor id the game reports. */
    private class Slot(val label: String, val glyph: (Canvas, Paint, Float, Float, Float) -> Unit, val powerup: Int, val id: Int)

    // Index = hotkey slot; mirrors prime_one/two_beams and prime_one/two_visors in Mods/FpsControls.cpp.
    private val slots1 = if (visor) arrayOf(
        Slot("COMBAT", Icons::combat, 17, 0), Slot("SCAN", Icons::scan, 5, 2),
        Slot("THERMAL", Icons::thermal, 9, 3), Slot("X-RAY", Icons::xray, 13, 1))
    else arrayOf(
        Slot("POWER", Icons::power, 0, 0), Slot("WAVE", Icons::wave, 2, 2),
        Slot("ICE", Icons::ice, 1, 1), Slot("PLASMA", Icons::plasma, 3, 3))
    private val slots2 = if (visor) arrayOf(
        Slot("COMBAT", Icons::combat, 8, 0), Slot("SCAN", Icons::scan, 9, 2),
        Slot("DARK", Icons::darkVisor, 10, 3), Slot("ECHO", Icons::echo, 11, 1))
    else arrayOf(
        Slot("POWER", Icons::power, 0, 0), Slot("DARK", Icons::darkBeam, 1, 1),
        Slot("LIGHT", Icons::lightBeam, 2, 2), Slot("ANNIHIL.", Icons::annihilator, 3, 3))
    // Prime 3 visors (prime_three_visors in Mods/FpsControls.cpp: hotkey k = visor id k, powerup slot 11 + k). Combat
    // and Scan confirmed owned (slots 11, 12) in the 2026-11-26 dumps, Command = id 2 / slot 13 confirmed in game
    // (label "CMD": "COMMAND" overflowed the wedge); id 3 = X-Ray assumed (its
    // wedges show a lock, no label, until owned). Prime 3 has no beam ring (beams stack, no switching).
    private val slots3 = if (visor) arrayOf(
        Slot("COMBAT", Icons::combat, 11, 0), Slot("SCAN", Icons::scan, 12, 1),
        Slot("CMD", Icons::command, 13, 2), Slot("X-RAY", Icons::xray, 14, 3))
    else slots1
    private val slots get() = when (game) { 2 -> slots2; 3 -> slots3; else -> slots1 }

    private val r0 = 150f; private val r1 = 330f
    private val fill = Paint(Paint.ANTI_ALIAS_FLAG)
    private val stroke = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE; strokeJoin = Paint.Join.ROUND }
    private val icon = iconPaint(2.6f)
    private val label = Paint(Paint.ANTI_ALIAS_FLAG).apply { textSize = 20f; textAlign = Paint.Align.CENTER }
    private val caption = Paint(Paint.ANTI_ALIAS_FLAG).apply { textSize = 20f; letterSpacing = 0.2f }
    private val dashes = DashPathEffect(floatArrayOf(10f, 8f), 0f)
    private val wedge = Path()
    private val outer = RectF(); private val inner = RectF()
    private var pressed = -1
    private var backdrop: android.graphics.Shader? = null
    private var backdropFor: MapTheme? = null

    private val dir get() = if (visor) 1f else -1f
    private val cx get() = if (visor) 0f else width.toFloat()
    private val cy get() = height.toFloat()
    private fun a0(k: Int) = 2f + k * 22f
    private fun a1(k: Int) = a0(k) + 20f

    private fun buildWedge(k: Int) {
        outer.set(cx - r1, cy - r1, cx + r1, cy + r1); inner.set(cx - r0, cy - r0, cx + r0, cy + r0)
        val s = a1(k) - a0(k)
        wedge.reset()
        if (visor) { // canvas angles are clockwise from +x: angle a (up from the bottom edge) = -a
            wedge.arcTo(outer, -a0(k), -s, true); wedge.arcTo(inner, -a1(k), s, false)
        } else {     // mirrored: 180 + a
            wedge.arcTo(outer, 180f + a0(k), s, true); wedge.arcTo(inner, 180f + a1(k), -s, false)
        }
        wedge.close()
    }

    private fun wedgeAt(x: Float, y: Float): Int {
        val dx = (x - cx) * dir; val dy = cy - y
        val r = hypot(dx, dy)
        if (r < r0 - 6f || r > r1 + 10f || dx < 0f) return -1
        val a = Math.toDegrees(atan2(dy, dx).toDouble()).toFloat()
        val k = ((a - 1f) / 22f).toInt()
        return if (a >= 1f && k in 0..3) k else -1
    }

    override fun onDraw(canvas: Canvas) {
        val t = Themes.shown
        val s = status
        // Solid ground under the ring that fades out at its edge, so it reads over any map.
        if (backdropFor !== t || backdrop == null) {
            backdropFor = t
            val solid = panelA(t, 236)
            backdrop = android.graphics.RadialGradient(cx, cy, r1 + 34f, intArrayOf(solid, solid, panelA(t, 0)),
                floatArrayOf(0f, r1 / (r1 + 34f), 1f), android.graphics.Shader.TileMode.CLAMP)
        }
        fill.shader = backdrop; fill.style = Paint.Style.FILL
        canvas.drawCircle(cx, cy, r1 + 34f, fill)
        fill.shader = null
        caption.typeface = t.typeface; caption.color = t.dim
        caption.textAlign = if (visor) Paint.Align.LEFT else Paint.Align.RIGHT
        canvas.drawText(if (visor) "VISOR" else "BEAM", cx + dir * 20f, 26f, caption)
        label.typeface = t.typeface
        for (k in 0 until 4) {
            val slot = slots[k]
            buildWedge(k)
            val owned = s != null && s.has(slot.powerup)
            val current = owned && (if (visor) s!!.visor else s!!.beam) == slot.id
            fill.color = when {
                owned && k == pressed -> ColorUtils.blendARGB(t.panel, t.accent, 0.5f)
                current -> ColorUtils.blendARGB(t.panel, t.accent, 0.22f)
                owned -> ColorUtils.blendARGB(t.panel, t.owned, 0.25f)
                else -> t.panel
            }
            canvas.drawPath(wedge, fill)
            stroke.pathEffect = if (owned) null else dashes
            stroke.strokeWidth = if (current) 2.5f else 2f
            stroke.color = when { current -> t.accent; owned -> t.owned; else -> t.locked }
            canvas.drawPath(wedge, stroke)
            stroke.pathEffect = null
            val am = Math.toRadians(((a0(k) + a1(k)) / 2).toDouble())
            val mx = cx + dir * 240f * cos(am).toFloat(); val my = cy - 240f * sin(am).toFloat()
            if (!owned) {
                icon.color = t.lockedIcon; Icons.lock(canvas, icon, mx, my, 13f)
                continue
            }
            val ink = if (current) t.accentInk else t.ownedInk
            icon.color = ink; slot.glyph(canvas, icon, mx, my - 10f, 16f)
            label.color = ink; canvas.drawText(slot.label, mx, my + 30f, label)
        }
    }

    override fun onTouchEvent(e: MotionEvent): Boolean {
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                val k = wedgeAt(e.x, e.y)
                if (k < 0) return false // not on the ring: let the map have it
                if (status?.has(slots[k].powerup) == true) {
                    pressed = k
                    performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY)
                    NativeLibrary.PrimeMapTouchSwitch(visor, k)
                    invalidate()
                }
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> if (pressed >= 0) { pressed = -1; invalidate() }
        }
        return true
    }
}

/** Round map buttons down the right edge: [follow, whole world] | [rotate with Samus, (Prime 2) light/dark, legend]. */
class ToolRailView(context: Context, private val map: PrimeMapView) : View(context) {
    companion object {
        const val SIZE = 100f; const val COUNT = 5 // the 5th (Light/Dark) only in Prime 2
        private const val GAP = 10f; private const val GROUP_GAP = 18f
        /** Top of button i. Prime 2 puts Light/Dark (4) above Legend (3), so Legend stays at the bottom. */
        fun buttonTop(i: Int, prime2: Boolean): Float {
            val slot = if (prime2 && i >= 3) 7 - i else i
            return 2f + slot * (SIZE + GAP) + (if (slot >= 2) GROUP_GAP else 0f)
        }
    }
    private val size = SIZE
    private val bg = Paint(Paint.ANTI_ALIAS_FLAG)
    private val icon = iconPaint(3.2f)
    private val r = RectF()
    private var pressed = -1
    private var drawnState = -1

    val preferredWidth get() = size.toInt() + 4
    val preferredHeight get() = (buttonTop(COUNT - 1, false) + SIZE).toInt() + 4

    private fun isOn(i: Int) = when (i) {
        0 -> map.follow && !map.browsing && !map.overview
        1 -> map.overview
        2 -> map.rotateWithSamus
        3 -> map.showLegend
        4 -> map.darkWorld
        else -> false
    }
    private fun shown(i: Int) = i < 4 || map.prime2

    private fun stateKey() = (if (map.follow) 1 else 0) or (if (map.rotateWithSamus) 2 else 0) or
        (if (map.showLegend) 4 else 0) or ((pressed + 1) shl 4) or
        (Themes.all.indexOf(Themes.current) shl 8) or (if (map.overview) 1 shl 12 else 0) or
        (if (map.browsing) 1 shl 13 else 0) or (if (map.darkWorld) 1 shl 14 else 0) or (if (map.prime2) 1 shl 15 else 0)

    /** Called from the poll: redraw only when a toggle or the theme changed. */
    fun refresh() { if (stateKey() != drawnState) invalidate() }

    private fun indexAt(y: Float): Int {
        for (i in 0 until COUNT) { val t = buttonTop(i, map.prime2); if (shown(i) && y >= t && y < t + size) return i }
        return -1
    }

    override fun onDraw(canvas: Canvas) {
        drawnState = stateKey()
        val t = Themes.shown
        for (i in 0 until COUNT) {
            if (!shown(i)) continue
            val y = buttonTop(i, map.prime2); r.set(2f, y, 2f + size, y + size)
            val on = isOn(i)
            bg.style = Paint.Style.FILL
            bg.color = when {
                i == pressed -> ColorUtils.blendARGB(t.panel, t.accent, 0.5f)
                on -> ColorUtils.blendARGB(t.panel, t.accent, 0.16f)
                else -> panelA(t, 238)
            }
            canvas.drawOval(r, bg)
            bg.style = Paint.Style.STROKE; bg.strokeWidth = 2f; bg.color = if (on) t.accent else t.edge
            canvas.drawOval(r, bg)
            icon.color = if (on || i == pressed) t.accentInk else t.ownedInk
            val x = r.centerX(); val cy = r.centerY()
            when (i) {
                0 -> Icons.follow(canvas, icon, x, cy, 22f)
                1 -> Icons.world(canvas, icon, x, cy, 22f)
                2 -> Icons.compass(canvas, icon, x, cy, 22f)
                3 -> Icons.legend(canvas, icon, x, cy, 22f)
                4 -> Icons.annihilator(canvas, icon, x, cy, 22f) // half light, half dark
            }
        }
    }

    override fun onTouchEvent(e: MotionEvent): Boolean {
        val i = indexAt(e.y)
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                if (i < 0) return false
                pressed = i; performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY); invalidate()
            }
            MotionEvent.ACTION_UP -> {
                if (i >= 0 && i == pressed) when (i) {
                    0 -> { PrimeMapController.backHome(); map.resetView() } // Samus, default zoom + tilt
                    1 -> when { // whole zone -> Zones overview -> whole zone
                        map.overview -> { map.overview = false; map.showWholeWorld() }
                        map.wholeWorldShown -> { map.overview = true; PrimeMapController.refreshZones() }
                        else -> map.showWholeWorld()
                    }
                    2 -> { map.rotateWithSamus = !map.rotateWithSamus; PrimeMapController.backHome(); map.resetView() }
                    3 -> map.showLegend = !map.showLegend
                    4 -> PrimeMapController.toggleDarkWorld()
                }
                pressed = -1; map.invalidate(); invalidate()
            }
            MotionEvent.ACTION_CANCEL -> { pressed = -1; invalidate() }
        }
        return true
    }
}

class PrimeMapPresentation(outer: Context, display: Display, private val useGl: Boolean) : Presentation(outer, display) {
    lateinit var mapView: PrimeMapView
    lateinit var visorRing: RingPadView
    lateinit var beamRing: RingPadView
    lateinit var rail: ToolRailView

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        // Never take input focus from the game window: controller keys must keep going to the top screen.
        window?.addFlags(
            WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE or WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON
        )
        // The game runs at 60 fps: ask the bottom screen for its 60 Hz mode (the Thor's is 120 Hz), which
        // halves the map's drawing work and heat for no visible loss.
        val cur = display.mode
        display.supportedModes.firstOrNull {
            abs(it.refreshRate - 60f) < 1f && it.physicalWidth == cur.physicalWidth && it.physicalHeight == cur.physicalHeight
        }?.let { m -> window?.let { w -> w.attributes = w.attributes.apply { preferredDisplayModeId = m.modeId } } }
        // Full-screen map (it draws the HUD chips itself) with floating tool buttons and corner rings.
        val root = FrameLayout(context)
        mapView = PrimeMapView(context)
        if (useGl) {
            // The world layer (rooms, doors, icons, marker) in OpenGL under the Canvas view (HUD, labels, legend).
            val glView = PrimeMapGL(context)
            root.addView(glView)
            mapView.gl = glView
            // If the GL layer fails, the Canvas renderer takes over (instead of a blank map).
            glView.onFailed = {
                mapView.gl = null; root.removeView(glView); mapView.invalidate()
                PrimeMapController.fellBack = true
            }
        }
        mapView.onDarkChanged = { applyTheme() }
        root.addView(mapView)
        rail = ToolRailView(context, mapView)
        root.addView(rail, FrameLayout.LayoutParams(rail.preferredWidth, rail.preferredHeight, Gravity.END or Gravity.TOP)
            .apply { setMargins(0, RAIL_TOP.toInt(), RAIL_RIGHT.toInt(), 0) })
        visorRing = RingPadView(context, true)
        root.addView(visorRing, FrameLayout.LayoutParams(380, 380, Gravity.START or Gravity.BOTTOM))
        beamRing = RingPadView(context, false)
        root.addView(beamRing, FrameLayout.LayoutParams(380, 380, Gravity.END or Gravity.BOTTOM))
        setContentView(root)
    }

    fun applyTheme() {
        mapView.invalidate(); visorRing.invalidate(); beamRing.invalidate(); rail.invalidate()
    }
}

object PrimeMapController {
    private var presentation: PrimeMapPresentation? = null
    private val handler = Handler(Looper.getMainLooper())
    private var worldId: Long = -1
    private var loading = false
    private var lastArea: MapArea? = null
    private var lastLogMs = 0L
    private var lastRedrawMs = 0L
    /** Samus's marker as last redrawn: smaller changes (sub-pixel noise while she stands still) don't redraw. */
    private var redrawPx = Float.NaN; private var redrawPy = 0f; private var redrawPz = 0f
    private var redrawHx = 0f; private var redrawHy = 0f
    /** Redraws asked for by poll since the last log line, by cause: marker moved, camera turning, idle pulse. */
    private var nMarker = 0; private var nTurn = 0; private var nIdle = 0
    private var lastPollNs = 0L
    private var lastDoorCount = -1
    /** HINT table indices last reported by the core (view.hints is rebuilt when they change). */
    private var lastHints = IntArray(0)
    /** When the state became invalid (0 = it is valid). */
    private var invalidSinceMs = 0L
    private var lastPx = 0f; private var lastPy = 0f; private var hadPos = false
    private var placedWid = -1L     // zone in which Samus's position has matched her room since it loaded
    private var offRoomSinceMs = 0L // when the check started failing (0 = not failing)
    private var firstX = Float.NaN; private var firstY = 0f; private var firstZ = 0f // first position after a load

    // ---- Zones: browsing another zone's map ----
    /** The zone Samus is in (the view may be showing another one). */
    private var homeWorld: MapWorld? = null
    private val worldCache = HashMap<Long, MapWorld>()
    private var browseId = -1L
    /** The zone being opened for browsing is shown in Dark Aether (picked from the dark Planet view). */
    private var browseDark = false
    /** Light/Dark button: the Aether shown when it isn't Samus's own (null = follow her). */
    private var darkView: Boolean? = null
    /** Samus's own Aether at the last poll: crossing a portal drops the override. */
    private var lastOwnDark = false
    /** Discovery of every zone from game memory: mlvl -> 4 visited words, 4 mapped words, map station used. */
    private val zoneWords = HashMap<Long, IntArray>()
    /** Every zone's done map objects (opened doors, Prime 2 used translators), for browsing it. */
    private val zoneDone = HashMap<Long, Set<Long>>()
    /** The id count each zoneDone set was built from (a set drops repeated ids, so its size can be smaller). */
    private val zoneDoneCount = HashMap<Long, Int>()
    /** Prime 3: every zone's per-room script layer bits (the view reads this same map, PrimeMapView.zoneLayers). */
    private val zoneLayers = HashMap<Long, IntArray>()
    /** Home zone of the last poll: a change re-derives everything that depends on zoneWords. */
    private var lastZonesWorld = -1L

    /** Bit i (area i, < 128) of the 4-word vector at words[off]. */
    private fun bit(words: IntArray, off: Int, i: Int) = i in 0 until 128 && ((words[off + i / 32] ushr (i % 32)) and 1) == 1
    private fun bitsOf(w: MapWorld, words: IntArray, off: Int) = BooleanArray(w.areas.size) { bit(words, off, it) }

    private fun explored(id: Long): Int =
        zoneWords[id]?.let { w -> (0 until 4).sumOf { Integer.bitCount(w[PrimeMapState.ZONE_VISITED + it]) } } ?: 0
    private fun areaVisited(id: Long, area: Int): Boolean =
        zoneWords[id]?.let { bit(it, PrimeMapState.ZONE_VISITED, area) } ?: false

    /** Prime 2 zone maps being loaded for the Planet view's light/dark room counts. */
    private val countLoads = HashSet<Long>()

    private fun loadedWorld(id: Long) = worldCache[id] ?: homeWorld?.takeIf { it.id == id }

    /** Visited rooms of a Prime 2 zone in one Aether; null while its map is not loaded (a load is started once;
     *  a missing map stays null, so the light count falls back to all visited rooms). */
    private fun exploredIn(id: Long, dark: Boolean): Int? {
        val words = zoneWords[id] ?: return 0
        val w = loadedWorld(id)
        if (w == null) {
            if (countLoads.add(id)) loadWorldAsync(id) { if (it != null) { countLoads.remove(id); refreshZones() } }
            return null
        }
        return w.areas.count { it.dark == dark && bit(words, PrimeMapState.ZONE_VISITED, it.index) }
    }

    /** Overview nodes + links: only zones with a visited room, only elevators you have used or seen.
     *  Prime 2 with Dark Aether showing: the dark zones with a visited dark room, under their own names. */
    private fun updateZoneView(view: PrimeMapView) {
        val dark = view.darkWorld
        view.zoneNodes = if (homeWorld?.game == 2) Zones.all.mapNotNull { z ->
            val n = exploredIn(z.mlvl, dark) ?: if (dark) 0 else explored(z.mlvl)
            if (n == 0 && (dark || z.mlvl != worldId)) return@mapNotNull null
            val name = if (dark) loadedWorld(z.mlvl)?.darkName ?: z.name else z.name
            ZoneNode(z, n, z.mlvl == worldId && dark == lastOwnDark, name)
        } else Zones.all.filter { it.mlvl == worldId || explored(it.mlvl) > 0 }
            .map { ZoneNode(it, explored(it.mlvl), it.mlvl == worldId) }
        if (dark) { view.zoneLinks = emptyList(); return } // Dark Aether has no elevators
        val ids = view.zoneNodes.mapTo(HashSet()) { it.def.mlvl }
        val links = ArrayList<ZoneLink>()
        val seen = HashSet<Pair<Long, Long>>()
        for (e in Zones.elevators) {
            if (e.zoneA !in ids || e.zoneB !in ids) continue
            if (!areaVisited(e.zoneA, e.areaA) && !areaVisited(e.zoneB, e.areaB)) continue
            if (seen.add(e.zoneA to e.zoneB)) links.add(ZoneLink(Zones.byId(e.zoneA)!!, Zones.byId(e.zoneB)!!, true))
        }
        // No elevators: the frigate crash and the crater are reached from Tallon directly.
        for (z in listOf(Zones.FRIGATE, Zones.CRATER))
            if (z in ids && Zones.TALLON in ids) links.add(ZoneLink(Zones.byId(Zones.TALLON)!!, Zones.byId(z)!!, false))
        view.zoneLinks = links
    }

    /** Debug: which rooms of a zone the game marks visited / mapped (names when that zone's map is loaded). */
    private fun logZone(id: Long, words: IntArray) {
        if (!BuildConfig.DEBUG) return // debug builds only: room lists every zone update
        val w = loadedWorld(id)
        fun names(off: Int) = (0 until 128).filter { bit(words, off, it) }
            .joinToString(", ") { i -> w?.areas?.getOrNull(i)?.let { "$i ${it.name}" } ?: "$i" }
        Log.i(TAG, "zone %08x station=%d visited=[%s] mapped=[%s]".format(id, words[PrimeMapState.ZONE_STATION],
            names(PrimeMapState.ZONE_VISITED), names(PrimeMapState.ZONE_MAPPED)))
    }

    fun refreshZones() { presentation?.mapView?.let { updateZoneView(it); it.invalidate() } }

    /** Show another zone's map (overview node or elevator label); focus = area index to centre on, or -1. */
    fun openZone(mlvl: Long, focus: Int) {
        val view = presentation?.mapView ?: return
        val dark = view.overview && view.darkWorld // a dark Planet view node opens that zone's Dark Aether map
        view.overview = false
        if (mlvl == worldId) {
            backHome()
            if (dark != view.darkWorld) toggleDarkWorld()
            homeWorld?.areas?.getOrNull(focus)?.let { view.focusArea(it) } ?: view.showWholeWorld()
            return
        }
        if (mlvl !in view.knownZones) return // never open a zone you have not been to
        browseDark = dark
        browseId = mlvl
        val cached = worldCache[mlvl]
        if (cached != null) { showBrowse(view, cached, focus); return }
        loadWorldAsync(mlvl) { w ->
            if (w != null) { if (browseId == mlvl) showBrowse(view, w, focus) }
            else if (browseId == mlvl) browseId = -1
        }
    }

    /** Load a zone's map JSON off the UI thread; done(null) when missing or bad. Caches what loads. */
    private fun loadWorldAsync(mlvl: Long, done: (MapWorld?) -> Unit) {
        thread {
            // The world id says which game it is: Prime 1 and 2 MLVL ids never collide, Prime 3's are 64-bit.
            val file = "%0${if (mlvl ushr 32 != 0L) 16 else 8}x.json".format(mlvl)
            val found = GAMES.map { (dir, g) -> File(dataRoot(), "$dir/$file") to g }
                .firstOrNull { it.first.exists() }
            val w = try { found?.let { MapWorld.load(it.first, it.second) } }
                catch (e: Exception) { Log.w(TAG, "bad map file ${found?.first}", e); null }
            handler.post { if (w != null) worldCache[mlvl] = w; done(w) }
        }
    }

    /** Forget the loaded zone and every zone's discovery (map shown again, or the game left). */
    private fun forgetWorld() {
        worldId = -1; lastArea = null; lastDoorCount = -1; hadPos = false
        homeWorld = null; browseId = -1; browseDark = false; darkView = null; lastOwnDark = false; zoneWords.clear(); zoneDone.clear(); zoneDoneCount.clear(); zoneLayers.clear(); lastZonesWorld = -1L
    }

    private fun showBrowse(view: PrimeMapView, w: MapWorld, focus: Int) {
        view.browsing = true; view.darkWorld = browseDark; darkView = null // its light map, or dark from a dark Planet view
        browseDark = false
        if (view.world !== w) view.world = w
        view.selectedArea = null; view.currentArea = null; view.hasPlayer = false
        applyZoneBits(view, w)
        w.areas.getOrNull(focus)?.let { view.focusArea(it) } ?: view.showWholeWorld()
    }

    private fun applyZoneBits(view: PrimeMapView, w: MapWorld) {
        // No data for this zone = nothing discovered: only always-visible rooms are drawn.
        val words = zoneWords[w.id]
        view.visited = words?.let { bitsOf(w, it, PrimeMapState.ZONE_VISITED) } ?: BooleanArray(w.areas.size)
        view.mapped = words?.let { bitsOf(w, it, PrimeMapState.ZONE_MAPPED) } ?: BooleanArray(w.areas.size)
        view.mapStation = words?.get(PrimeMapState.ZONE_STATION) == 1
        val done = zoneDone[w.id] ?: emptySet()
        view.doneObjects = if (w.doneEids.isEmpty()) done else done.mapTo(HashSet()) { w.doneId(it) }
    }

    /** Light/Dark rail button (Prime 2): show the other Aether, like START on the in-game map. */
    fun toggleDarkWorld() {
        val view = presentation?.mapView ?: return
        val want = !view.darkWorld
        val own = if (view.browsing) false else lastOwnDark
        darkView = if (want == own) null else want
        view.darkWorld = want; view.selectedArea = null
        if (view.overview) updateZoneView(view)
        view.invalidate()
    }

    /** Back to the zone Samus is in (Back to Samus chip, Follow, Rotate, double tap). */
    fun backHome() {
        val view = presentation?.mapView ?: return
        view.overview = false
        if (darkView != null) { darkView = null; view.darkWorld = lastOwnDark } // back to Samus's own Aether
        if (!view.browsing && browseId < 0) return
        browseId = -1
        view.browsing = false
        view.selectedArea = null
        if (view.world !== homeWorld) view.world = homeWorld
        // Browsing loaded the other zone's visited/mapped/station bits into the view: put the home zone's back
        // (poll() only re-applies them when a zone record changes).
        homeWorld?.let { applyZoneBits(view, it) } ?: resetDiscovery(view)
        lastDoorCount = -1 // re-apply opened doors on the next poll
        view.invalidate()
    }

    // Read the game once per display frame (the core records Samus every game frame).
    private val tick = object : Choreographer.FrameCallback {
        override fun doFrame(frameTimeNanos: Long) {
            // The game makes 60 frames a second, so poll at most that often (every vsync on a 60 Hz panel).
            if (frameTimeNanos - lastPollNs >= MIN_POLL_NS) { lastPollNs = frameTimeNanos; poll(frameTimeNanos) }
            Choreographer.getInstance().postFrameCallback(this)
        }
    }

    /** True while the map is on the second screen (the in-game menu shows the theme button only then). */
    val isShowing get() = presentation != null

    private const val PREFS = "primemap"

    fun themeMenuLabel() = "Map theme: ${Themes.current.label}"

    /** In-game menu button: next theme, saved for next time, applied at once. Returns the new label. */
    fun cycleTheme(context: Context): String {
        Themes.current = Themes.next(Themes.current)
        context.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit().putString("theme", Themes.current.id).apply()
        presentation?.applyTheme()
        return themeMenuLabel()
    }

    private fun prefs(context: Context) = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
    private fun mapScreenOn(context: Context) = prefs(context).getBoolean("enabled", true)
    private fun secondDisplay(activity: Activity): Display? {
        val dm = activity.getSystemService(Context.DISPLAY_SERVICE) as DisplayManager
        val mine = activity.windowManager.defaultDisplay.displayId
        return dm.getDisplays(DisplayManager.DISPLAY_CATEGORY_PRESENTATION).firstOrNull { it.displayId != mine }
    }

    /** The in-game menu shows "Map screen: On/Off" only on a device with a second screen. */
    fun hasSecondScreen(activity: Activity) = secondDisplay(activity) != null
    /** The GPU map layer failed and this map runs on the Canvas renderer (until the map screen is shown again). */
    var fellBack = false

    /** "Map screen: On", "On (fallback)" after a GPU failure, or "Off". */
    fun screenMenuLabel(context: Context) =
        "Map screen: " + if (!mapScreenOn(context)) "Off" else if (fellBack) "On (fallback)" else "On"

    /** In-game menu button: turn the bottom-screen map off (the core stops reading too) or back on; saved. */
    fun toggleMapScreen(activity: Activity): String {
        val on = !mapScreenOn(activity)
        prefs(activity).edit().putBoolean("enabled", on).apply()
        if (on) start(activity) else stop()
        Log.i(TAG, "map screen " + if (on) "on" else "off")
        return screenMenuLabel(activity)
    }

    fun start(activity: Activity) {
        if (presentation != null || !mapScreenOn(activity)) return
        Themes.current = Themes.byId(prefs(activity).getString("theme", null))
        val target = secondDisplay(activity) ?: return
        try {
            // "gl" (default on): the OpenGL world layer; false = the Canvas renderer (build62 and earlier).
            val useGl = prefs(activity).getBoolean("gl", true)
            val p = PrimeMapPresentation(activity, target, useGl)
            p.show()
            presentation = p
            fellBack = false // a new map tries the GPU layer again
            // The new view has no world loaded: forget the old one so poll() reloads it (otherwise
            // returning from Settings etc. leaves the map on "Waiting for game...").
            forgetWorld(); invalidSinceMs = 0L
            NativeLibrary.SetPrimeMapEnabled(true)
            ensureMapData(activity)
            Choreographer.getInstance().postFrameCallback(tick)
            Log.i(TAG, "map shown on display ${target.displayId} (" + (if (useGl) "GL" else "Canvas") + " renderer)")
        } catch (e: Exception) {
            Log.w(TAG, "could not show map presentation", e)
        }
    }

    fun stop() {
        Choreographer.getInstance().removeFrameCallback(tick)
        if (presentation != null) NativeLibrary.SetPrimeMapEnabled(false)
        presentation?.dismiss()
        presentation = null
    }

    private fun dataRoot() = File(DirectoryInitialization.getUserDirectory(), "PrimeMap")

    // ---- Map data: built once from the player's own Trilogy disc (no game data ships with the app) ----
    private const val EXTRACTING = "Reading map data from your game..."
    /** True while the background extraction runs (one at a time). */
    @Volatile private var extracting = false
    /** True while extracting a game that has no map data yet: poll() then shows EXTRACTING instead of a zone. */
    @Volatile private var extractingMissing = false
    private var retriedIncomplete = false

    /** Builds PrimeMap/mp1..mp3 (zone JSON + index.json) from the game being played when a game's index.json is
     *  missing. The core checks the disc is the Trilogy and skips games that are already there. A few seconds, on a
     *  background thread; the zone loads afterwards. */
    private fun ensureMapData(activity: Activity) {
        if (extracting) return
        val missing = GAMES.any { (dir, _) -> !File(dataRoot(), "$dir/index.json").exists() }
        val incomplete = GAMES.any { (dir, _) -> File(dataRoot(), "$dir/incomplete").exists() }
        // Worlds that could not be read are tried again once per app run (not on every resume).
        if (!missing && (!incomplete || retriedIncomplete)) return
        val game = activity.intent.getStringArrayExtra(EmulationActivity.EXTRA_SELECTED_GAMES)?.firstOrNull() ?: return
        if (!missing) retriedIncomplete = true
        extracting = true
        extractingMissing = missing
        val root = dataRoot().path
        thread(name = "PrimeMapExtract") {
            // Below the emulator's threads: the game is booting while this reads the disc.
            android.os.Process.setThreadPriority(android.os.Process.THREAD_PRIORITY_BACKGROUND)
            val t0 = SystemClock.uptimeMillis()
            val result = try { NativeLibrary.ExtractPrimeMapData(game, root) }
                catch (e: Throwable) { Log.w(TAG, "map data extraction failed", e); "error" }
            Log.i(TAG, "map data: ${result.ifEmpty { "not the Trilogy" }} (${SystemClock.uptimeMillis() - t0} ms)")
            handler.post {
                extracting = false
                extractingMissing = false
                forgetWorld() // poll() loads the current zone again, now from the new files
                presentation?.mapView?.let { it.status = WAITING; it.invalidate() }
            }
        }
    }
    private val GAMES = listOf("mp1" to 1, "mp2" to 2, "mp3" to 3)

    private fun resetDiscovery(view: PrimeMapView) {
        view.visited = null; view.mapped = null; view.mapStation = false; view.doneObjects = emptySet(); lastDoorCount = -1
        view.hints = emptyList(); lastHints = IntArray(0)
    }

    /** Hide the marker until Samus is placed again (zone change, load, no transform). */
    private fun resetPlacement() { placedWid = -1L; offRoomSinceMs = 0L; firstX = Float.NaN }

    private fun playerPlaced(wid: Long, memArea: Long, x: Float, y: Float, z: Float, nowMs: Long): Boolean {
        // Checked only until the first match after a zone change or a load, so a jump above a room's map
        // box can't hide her later.
        if (wid == placedWid) return true
        val w = homeWorld?.takeIf { it.id == wid } ?: return false // zone still loading
        val area = if (memArea in 0 until w.areas.size) w.areas[memArea.toInt()] else null
        if (offRoomSinceMs == 0L) offRoomSinceMs = nowMs
        val inRoom = area == null || area.contains(x, y, z, 3f) ||
            (nowMs - offRoomSinceMs >= 5000L && w.areas.any { it.contains(x, y, z, 3f) })
        if (!inRoom) return false
        // During an elevator ride the game already puts Samus in the destination room, standing still: wait
        // until she has moved there (a load into a save room shows her once she takes a step).
        if (firstX.isNaN()) { firstX = x; firstY = y; firstZ = z; return false }
        val dx = x - firstX; val dy = y - firstY; val dz = z - firstZ
        val ok = dx * dx + dy * dy + dz * dz >= 0.25f
        if (ok) { resetPlacement(); placedWid = wid; Log.i(TAG, "Samus placed in %s".format(area?.name)) }
        return ok
    }

    /** Samus's transform as drawn: one game frame behind, blended between the core's last two samples. */
    private val drawnXf = FloatArray(12)

    /** Fills drawnXf for display time nowNs. Game frames don't line up with the display's refreshes, so drawing
     *  the newest sample makes some redraws show no movement and others two frames' worth (jitter). Drawing one
     *  sample period (t1 - t0, ~17 ms at 60 fps) behind lands between the last two samples nearly always. */
    private fun interpolateXf(st: DoubleArray, nowNs: Long) {
        val xf = PrimeMapState.XF
        val tail = st.size - PrimeMapState.TAIL
        val t1 = st[tail]; val t0 = st[tail + 1]; val prev = tail + 2
        val dx = st[xf + 3] - st[prev + 3]; val dy = st[xf + 7] - st[prev + 7]; val dz = st[xf + 11] - st[prev + 11]
        // The core sends the same sample as prev after a gap (t1 == t0); a same-zone teleport (> 20 units) is not
        // blended either.
        val f = if (t1 <= t0 || dx * dx + dy * dy + dz * dz > 400.0) 1.0
                else ((nowNs - (t1 - t0) - t0) / (t1 - t0)).coerceIn(0.0, 1.0)
        for (i in 0 until 12) drawnXf[i] = (st[prev + i] + (st[xf + i] - st[prev + i]) * f).toFloat()
    }

    /** Moves Samus's marker and heading to the transform m (3x4 row-major). */
    private fun updateMarker(view: PrimeMapView, st: DoubleArray, m: FloatArray) {
        val x = m[3]; val y = m[7]; val z = m[11]
        view.hasPlayer = !view.browsing
        view.px = x; view.py = y; view.pz = z
        val rolling = st[PrimeMapState.BALL].toInt() in 1..3
        var rollSet = false
        if (rolling) {
            // Morph Ball: the transform spins with the rolling ball, so face the way she is rolling
            // instead (eased), and keep the last heading while the ball is still.
            val mx = x - lastPx; val my = y - lastPy
            val d = sqrt(mx * mx + my * my)
            if (d >= 20f) rollSet = true // teleport/load: start over from here
            else if (hadPos && d > 0.15f) {
                rollSet = true
                val nx = view.hx * 0.6f + mx / d * 0.4f; val ny = view.hy * 0.6f + my / d * 0.4f
                val nl = sqrt(nx * nx + ny * ny)
                if (nl > 1e-3f) { view.hx = nx / nl; view.hy = ny / nl }
            }
        } else {
            val fx = m[1]; val fy = m[5]
            val fl = sqrt(fx * fx + fy * fy)
            if (fl > 1e-3f) { view.hx = fx / fl; view.hy = fy / fl }
        }
        // Morph Ball: measure the roll from the last position that set the heading, so slow rolls still
        // add up past the threshold now that this runs every display frame.
        if (!rolling || !hadPos || rollSet) { lastPx = x; lastPy = y }
        hadPos = true
    }

    private fun poll(nowNs: Long) {
        val p = presentation ?: return
        val view = p.mapView
        val st = try { NativeLibrary.GetPrimeMapState() } catch (e: Throwable) { return }
        val status = PlayerStatus.from(st, view.player)
        val game = homeWorld?.game ?: 1
        view.player = status; p.visorRing.status = status; p.beamRing.status = status
        p.visorRing.game = game; p.beamRing.game = game
        // Prime 3 beams stack instead of switching: no beam ring.
        val beams = if (game == 3) View.GONE else View.VISIBLE
        if (p.beamRing.visibility != beams) p.beamRing.visibility = beams
        p.rail.refresh()
        val xf = PrimeMapState.XF
        val nowMs = SystemClock.uptimeMillis()
        if (nowMs - lastLogMs >= 3000L) {
            lastLogMs = nowMs
            // Debug builds only: the 3 s state + redraw counters line (performance work).
            if (BuildConfig.DEBUG) Log.i(TAG, "state valid=%.0f world=%08x pos=%.1f,%.1f,%.1f area=%s %s | 3s: draws=%d gl=%d marker=%d turn=%d idle=%d".format(
                st[PrimeMapState.VALID], PrimeMapState.worldId(st),
                st[xf + 3], st[xf + 7], st[xf + 11], lastArea?.name, status, view.draws, view.glFrames, nMarker, nTurn, nIdle))
            view.draws = 0; view.glFrames = 0; nMarker = 0; nTurn = 0; nIdle = 0
        }
        if (st[PrimeMapState.VALID] != 1.0) {
            if (view.hasPlayer) { view.hasPlayer = false; view.invalidate() }
            hadPos = false; resetPlacement(); lastArea = null
            // Left Prime 1 (Trilogy menu, Prime 2/3, emulation stopping) for over a second:
            // drop the old world so its map doesn't linger. Short gaps (loads) keep it.
            if (invalidSinceMs == 0L) invalidSinceMs = nowMs
            if (nowMs - invalidSinceMs >= 1000L && view.world != null) {
                forgetWorld()
                view.browsing = false; view.overview = false; view.darkWorld = false
                view.world = null
                view.currentArea = null
                view.selectedArea = null
                resetDiscovery(view)
                view.status = WAITING
                view.invalidate()
            }
            return
        }
        invalidSinceMs = 0L
        val wid = PrimeMapState.worldId(st)
        if (extractingMissing) {
            if (view.world == null && view.status != EXTRACTING) { view.status = EXTRACTING; view.invalidate() }
        } else if (wid != worldId && !loading) {
            loading = true
            loadWorldAsync(wid) { w ->
                    loading = false
                    worldId = wid
                    lastArea = null
                    homeWorld = w
                    if (browseId == wid) { browseId = -1; view.browsing = false } // rode into the zone being viewed
                    if (!view.browsing) { view.world = w; view.selectedArea = null; resetDiscovery(view) }
                    if (w == null) view.status = "No map data for world %08x".format(wid)
                    view.invalidate()
            }
        }
        // xf is a 3x4 row-major matrix; translation in column 3, facing (+Y local) in column 1.
        val x = st[xf + 3].toFloat(); val y = st[xf + 7].toFloat(); val z = st[xf + 11].toFloat()
        // While a zone or save loads (elevator rides, starting the game) the transform is stale or zero for a
        // moment and would put Samus in a random spot: hide her until the position lies in the room the game
        // says she is in. Fallback (in case a room's map box is too small): after 5 s, any room's box will do.
        val memArea = if (st[PrimeMapState.INFO_OK] == 1.0) st[PrimeMapState.CUR_AREA].toLong() else -1L
        // (0,0,0) = no transform yet (seen for a moment after an elevator load): never a real spot.
        val noPos = x == 0f && y == 0f && z == 0f
        if (noPos) { resetPlacement(); lastArea = null }
        val placed = !noPos && playerPlaced(wid, memArea, x, y, z, nowMs)
        // Only the marker waits: the rooms, doors and zones below still update while she is hidden.
        if (placed) { interpolateXf(st, nowNs); updateMarker(view, st, drawnXf) } else {
            if (view.hasPlayer) { view.hasPlayer = false; view.invalidate() }
            hadPos = false
        }

        // Every zone's discovery (after the opened doors in the JNI array).
        var zonesChanged = wid != lastZonesWorld
        lastZonesWorld = wid
        val zb = PrimeMapState.DOORS + st[PrimeMapState.DOOR_COUNT].toInt()
        if (zb < st.size) {
            val zc = st[zb].toInt()
            for (i in 0 until zc) {
                val o = zb + 1 + i * PrimeMapState.ZONE_STRIDE
                if (o + PrimeMapState.ZONE_WORDS >= st.size) break
                val id = PrimeMapState.zoneId(st, o)
                val old = zoneWords[id]
                if (old != null && (0 until PrimeMapState.ZONE_WORDS).all { old[it] == st[o + 1 + it].toLong().toInt() }) continue
                val words = IntArray(PrimeMapState.ZONE_WORDS) { st[o + 1 + it].toLong().toInt() }
                logZone(id, words)
                zoneWords[id] = words
                zonesChanged = true
            }
            // The hints the in-game map shows (after the zones): count + HINT table indices.
            val hiAt = zb + 1 + zc * PrimeMapState.ZONE_STRIDE
            // A count that doesn't fit means a malformed array: skip the hints and the done lists after them.
            val hn = st.getOrNull(hiAt)?.toInt()?.takeIf { it >= 0 && hiAt + it < st.size } ?: -1
            // Compared in place: a new array only when the list changed (rare), not every poll.
            var hintsChanged = hn >= 0 && hn != lastHints.size
            if (hn >= 0) for (i in 0 until min(hn, lastHints.size)) if (st[hiAt + 1 + i].toInt() != lastHints[i]) hintsChanged = true
            if (hintsChanged) {
                val idx = IntArray(hn) { st[hiAt + 1 + it].toInt() }
                lastHints = idx
                val h = idx.flatMap { Hints.locations(game, it) }.distinct()
                Log.i(TAG, "hints %s -> %s".format(idx.joinToString(), h.joinToString { "zone %x area %d%s".format(it.zone, it.area, if (it.dark) " dark" else "") }))
                view.hints = h; view.invalidate()
            }
            // Each zone's done objects (they only ever grow, so a changed count means a changed list).
            var at = hiAt + 1 + hn
            for (i in 0 until if (hn >= 0) zc else 0) {
                val n = st.getOrNull(at)?.toInt() ?: break
                if (at + n >= st.size) break
                val id = PrimeMapState.zoneId(st, zb + 1 + i * PrimeMapState.ZONE_STRIDE)
                if (zoneDoneCount[id] != n) {
                    zoneDoneCount[id] = n
                    zoneDone[id] = (1..n).mapTo(HashSet(n * 2)) { st[at + it].toLong() }
                    zonesChanged = true
                }
                at += 1 + n
                // Then (Prime 3) each room's script layer bits: compared in place, a new array only on a change.
                val lc = st.getOrNull(at)?.toInt() ?: break
                if (at + lc >= st.size) break
                val old = zoneLayers[id]
                if (old == null || old.size != lc || (0 until lc).any { old[it] != st[at + 1 + it].toLong().toInt() }) {
                    zoneLayers[id] = IntArray(lc) { st[at + 1 + it].toLong().toInt() }
                    view.zoneLayers = zoneLayers; view.invalidate()
                }
                at += 1 + lc
            }
        }
        if (zonesChanged) {
            view.knownZones = zoneWords.keys.filterTo(HashSet()) { explored(it) > 0 } + wid
            if (view.overview) updateZoneView(view)
            if (view.browsing) view.world?.let { applyZoneBits(view, it) }
        }

        val w = homeWorld
        if (w != null && w.id == wid && !view.browsing) {
            val infoOk = st[PrimeMapState.INFO_OK] == 1.0
            val memRoom = if (memArea in 0 until w.areas.size) w.areas[memArea.toInt()] else null
            // Before Samus is placed the room index can still be the old zone's for a moment (elevator rides):
            // trust it only once her position is inside it.
            if (memRoom != null && (placed || (!noPos && memRoom.contains(x, y, z, 3f)))) {
                lastArea = memRoom
            } else if (placed) {
                // Fallback: smallest area box containing Samus, sticky while she stays inside it.
                val keep = lastArea?.takeIf { it.contains(x, y, z, 0.5f) }
                val area = keep ?: w.areas.filter { it.contains(x, y, z, 0.5f) }.minByOrNull { it.volume }
                if (area != null) lastArea = area
            }
            view.currentArea = lastArea
            val ownDark = lastArea?.dark ?: false
            if (ownDark != lastOwnDark) { lastOwnDark = ownDark; darkView = null } // she went through a portal
            view.darkWorld = darkView ?: ownDark
            if (infoOk) {
                // Discovery comes from this zone's record (the same CMapWorldInfo), like a browsed zone's;
                // the fixed header fields are the fallback when the zone list could not be read.
                if (zoneWords[wid] != null) { if (zonesChanged || view.visited == null) applyZoneBits(view, w) }
                else {
                    val words = IntArray(8) { st[PrimeMapState.VISITED + it].toLong().toInt() } // visited, then mapped
                    view.visited = bitsOf(w, words, 0); view.mapped = bitsOf(w, words, 4); view.mapStation = false
                }
                // Opened doors only ever get added, so rebuild the set only when the count changes.
                val nd = st[PrimeMapState.DOOR_COUNT].toInt()
                if (nd != lastDoorCount) {
                    lastDoorCount = nd
                    view.doneObjects = (0 until nd).mapTo(HashSet(nd * 2)) { w.doneId(st[PrimeMapState.DOORS + it].toLong()) }
                }
            }
            // On a failed read keep the last good discovery state for this world (never fall back
            // to "show everything").
        }
        // Redraw when Samus or the camera moved, else at 20 Hz (the current room pulses).
        // Redraw for the marker only when it moved visibly since the last redraw: 0.01 units (~0.05 px at the
        // default zoom) or ~0.06 degrees of heading. Exact compares redrew every poll on tiny float changes.
        val markerMoved = view.hasPlayer && !view.overview &&
            (redrawPx.isNaN() || abs(view.px - redrawPx) + abs(view.py - redrawPy) + abs(view.pz - redrawPz) > 0.01f ||
                abs(view.hx - redrawHx) + abs(view.hy - redrawHy) > 1e-3f)
        val turning = view.turning && !view.overview
        val idle = nowMs - lastRedrawMs >= IDLE_REDRAW_MS
        if (markerMoved || turning || idle) {
            if (markerMoved) nMarker++ else if (turning) nTurn++ else nIdle++
            lastRedrawMs = nowMs
            redrawPx = view.px; redrawPy = view.py; redrawPz = view.pz; redrawHx = view.hx; redrawHy = view.hy
            view.refreshWorld()
        }
    }
}
