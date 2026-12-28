// SPDX-License-Identifier: GPL-2.0-or-later

package org.dolphinemu.dolphinemu.ui.specimen

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.DashPathEffect
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RadialGradient
import android.graphics.RectF
import android.graphics.Shader
import android.graphics.Typeface
import android.graphics.drawable.Drawable
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.LayerDrawable
import android.util.TypedValue
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.TextClock
import android.widget.TextView
import androidx.annotation.StringRes
import org.dolphinemu.dolphinemu.BuildConfig
import org.dolphinemu.dolphinemu.R
import java.io.IOException

/** Pixels per unit of the design, before [StageHolder] scales it */
private const val UNIT = SpecimenRenderer.WIDTH / 960
private fun px(units: Int) = units * UNIT

/** Prime Recomp: the colours of one design; the left side is the same in all three (design/enemy/panes.py) */
class HomePalette(
    val text: Int, val quiet: Int, /** Play */ val accent: Int, val onAccent: Int, /** The games' rings */ val ring: Int,
    /** The shade behind the left side, without alpha */ val veil: Int
) {
    companion object {
        fun of(design: HomeDesign) = when (design) {
            HomeDesign.SPECIMEN -> HomePalette(0xeafaf4, 0xa9cfc4, 0x6df0b4, 0x04180f, 0x6df0b4, 0x040d10)
            HomeDesign.SKYWARD -> HomePalette(0xfdf3df, 0xd9c5a0, 0xf0c469, 0x231504, 0xf0c469, 0x100b06)
            HomeDesign.FIELD_LAB -> HomePalette(0xeaf7fb, 0xa9c8d4, 0xff8a4c, 0x1d0c03, 0x7fe0ff, 0x040e14)
        }
    }
}

private fun opaque(rgb: Int) = rgb or (0xff shl 24)
private var palette = HomePalette.of(HomeDesign.SPECIMEN)
private val TEXT get() = opaque(palette.text)
private val QUIET get() = opaque(palette.quiet)
private val ACCENT get() = opaque(palette.accent)
private val ON_ACCENT get() = opaque(palette.onAccent)
private val RING get() = opaque(palette.ring)
private fun faint(color: Int, alpha: Int) = (color and 0xffffff) or (alpha shl 24)

/** Which colour of the palette a text has */
private enum class Ink {
    TEXT, QUIET, ON_ACCENT, KEY;

    val color
        get() = when (this) {
            TEXT -> opaque(palette.text)
            QUIET -> opaque(palette.quiet)
            ON_ACCENT -> opaque(palette.onAccent)
            KEY -> Color.rgb(7, 21, 28)
        }
}


/**
 * Prime Recomp: the interface over the Specimen screen's picture. Laid out for 960 x 540 units, like the design, and scaled to the
 * screen as a whole ([StageHolder]).
 */
class HomeInterface(private val context: Context, stage: FrameLayout, private val actions: Actions) {
    interface Actions {
        fun onChooseDisc()
        fun onRetry()
        fun onPlay()
        fun onSettings(from: View)
        fun onAbout(from: View)
        fun onScan()
        fun onResolution()
        fun onHdTextures()
        fun onImportTextures()
        fun onImportSave()
        fun onMusic()
        fun onControls()
        fun onCheckGames()
        fun onAdvanced()
        fun onDolphinAbout()
        fun onLicenses()
    }

    /** What is shown on the left: the disc or home pane, or one of the pages over it */
    enum class Page { MAIN, SETTINGS, ABOUT }

    var page = Page.MAIN
        private set

    /** The button that gets the focus when the main pane is back */
    private var focusOnReturn: View? = null

    /** Each text's colour, for a change of palette */
    private val inks = HashMap<TextView, Ink>()
    private val keys = ArrayList<GradientDrawable>()
    private val menuButtons = ArrayList<MenuButton>()
    private val drawn = ArrayList<View>()

    private val regular = font(context, 400)
    private val medium = font(context, 500)
    private val strong = font(context, 600)

    private val tags = TagView(context, medium)
    private val veil = View(context).apply { background = veilDrawable() }
    private val bars = FrameLayout(context)
    private val discLabel = text("", 15, Ink.QUIET)
    private val battery = BatteryView(context).also(drawn::add)
    private val batteryLabel = text("", 15)
    private val selectHint = hint("A", R.string.prime_home_select)
    private val scanHint = hint("X", R.string.prime_home_scan).apply {
        isClickable = true
        setOnClickListener { actions.onScan() }
        visibility = View.GONE
    }
    private val backHint = hint("B", R.string.prime_home_back).apply {
        isClickable = true
        setOnClickListener { closePage() }
        visibility = View.GONE
    }
    private val keepOpenHint = text(context.getString(R.string.prime_home_keep_open), 16, Ink.QUIET)

    private val discButton = MenuButton(true)
    private val discMessage = text("", 16, Ink.QUIET)
    private val discPane = pane(16, title(), menu(discButton), discMessage)

    private val readingTitle = heading("")
    private val readingPane = pane(8, readingTitle, text(context.getString(R.string.prime_home_moment), 17, Ink.QUIET))

    private val percent = text("", 92, weight = strong).apply {
        letterSpacing = -.03f
        fontFeatureSettings = "tnum"
        setLineHeight(px(88))
    }
    private val timeLeft = text("", 20)
    private val preparingRows = GAMES.map { GameRow(it) }
    private val preparingPane =
        pane(12, heading(context.getString(R.string.prime_recomp_preparing_all)), percent, timeLeft, rows(preparingRows))

    private val playButton = MenuButton(true)
    private val homeMessage = text("", 16)
    private val homeRows = GAMES.drop(1).map { GameRow(it) }
    private val homeStates = rows(homeRows)
    private val homePane = pane(16, title(), menu(playButton), homeStates)

    private val resolutionButton = MenuButton(false)
    private val hdButton = MenuButton(false)
    private val musicButton = MenuButton(false)
    private val settingsPane = pane(
        16, heading(context.getString(R.string.prime_home_settings)),
        column(
            SETTINGS_WIDTH, 36, 4, resolutionButton, hdButton,
            button(R.string.prime_home_import_textures) { actions.onImportTextures() }, musicButton,
            button(R.string.prime_home_controls) { actions.onControls() },
            button(R.string.prime_home_import_save) { actions.onImportSave() },
            button(R.string.prime_home_change_disc) { actions.onChooseDisc() },
            button(R.string.prime_home_check_games) { actions.onCheckGames() },
            button(R.string.prime_home_advanced) { actions.onAdvanced() },
            button(R.string.prime_home_back) { closePage() }
        )
    )

    private val aboutBack = button(R.string.prime_home_back) { closePage() }
    private val aboutPane = pane(
        16, heading(context.getString(R.string.prime_home_about)),
        text(context.getString(R.string.prime_home_about_text), 15).apply { setLineHeight(px(21)) },
        text(context.getString(R.string.prime_home_version, BuildConfig.VERSION_NAME, BuildConfig.GIT_HASH.take(10)), 14, Ink.QUIET),
        column(
            SETTINGS_WIDTH, 44, 6, button(R.string.prime_home_licenses) { actions.onLicenses() },
            button(R.string.prime_home_dolphin_about) { actions.onDolphinAbout() }, aboutBack
        )
    )

    private val white = WhiteView(context)
    private val black = View(context).apply {
        setBackgroundColor(Color.BLACK)
        alpha = 0f
    }

    init {
        playButton.setUp(R.string.prime_home_play, true) { actions.onPlay() }
        resolutionButton.setUp(R.string.prime_home_resolution, false) { actions.onResolution() }
        hdButton.setUp(R.string.prime_home_hd_textures, false) { actions.onHdTextures() }
        musicButton.setUp(R.string.prime_home_music, false) { actions.onMusic() }
        for (row in homeRows)
            row.show(1f, context.getString(R.string.prime_home_ready))
        showDiscPane(null, false)

        val right = LinearLayout(context).apply {
            gravity = Gravity.CENTER_VERTICAL
            addView(TextClock(context).apply {
                style(this, 15, Ink.TEXT, regular)
                format12Hour = "h:mm"
                format24Hour = "HH:mm"
            })
            addView(battery, LinearLayout.LayoutParams(px(28), px(14)).apply {
                marginStart = px(14)
                marginEnd = px(6)
            })
            addView(batteryLabel)
        }
        val hints = LinearLayout(context).apply {
            gravity = Gravity.CENTER_VERTICAL
            addView(selectHint)
            addView(backHint, LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT
            ).apply { marginStart = px(22) })
            addView(scanHint, LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT
            ).apply { marginStart = px(22) })
        }
        bars.addView(discLabel, place(Gravity.TOP or Gravity.START, 40, 14))
        bars.addView(right, place(Gravity.TOP or Gravity.END, 28, 14))
        bars.addView(hints, place(Gravity.BOTTOM or Gravity.START, 40, 12))
        bars.addView(keepOpenHint, place(Gravity.BOTTOM or Gravity.END, 28, 12))
        bars.addView(homeMessage, place(Gravity.BOTTOM or Gravity.END, 28, 12))

        fun all() = FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT)
        stage.clipChildren = false
        stage.layoutDirection = View.LAYOUT_DIRECTION_LTR // the picture is not mirrored either
        stage.addView(tags, all())
        stage.addView(veil, all())
        stage.addView(bars, all())
        for (p in listOf(discPane, readingPane, preparingPane, homePane, settingsPane, aboutPane)) {
            val width = when (p) {
                settingsPane -> SETTINGS_WIDTH
                aboutPane -> ABOUT_WIDTH
                else -> 262
            }
            stage.addView(p, FrameLayout.LayoutParams(px(width), FrameLayout.LayoutParams.WRAP_CONTENT).apply {
                leftMargin = px(40)
                topMargin = px(54)
            })
        }
        stage.addView(white, all())
        stage.addView(black, all())
    }

    /** The colours of a design, and Field lab's scan */
    fun setDesign(design: HomeDesign) {
        palette = HomePalette.of(design)
        for ((v, ink) in inks) v.setTextColor(ink.color)
        for (k in keys) k.setColor(TEXT)
        for (b in menuButtons) b.recolor()
        for (v in drawn) v.invalidate()
        veil.background = veilDrawable()
        scanHint.visibility = if (design == HomeDesign.FIELD_LAB) View.VISIBLE else View.GONE
    }

    /** message: what is wrong; null: how it works */
    fun showDiscPane(message: String?, retry: Boolean) {
        discMessage.text = message ?: context.getString(R.string.prime_home_disc_hint)
        paint(discMessage, if (message == null) Ink.QUIET else Ink.TEXT)
        if (retry)
            discButton.setUp(R.string.prime_home_retry, false) { actions.onRetry() }
        else
            discButton.setUp(R.string.prime_home_choose_disc, false) { actions.onChooseDisc() }
    }

    /** Opens a page over the disc or home pane; [from] gets the focus back when it closes */
    fun openPage(p: Page, from: View?) {
        if (page == Page.MAIN)
            focusOnReturn = from
        page = p
    }

    fun closePage() {
        page = Page.MAIN
    }

    /** The settings' current values */
    fun setSettings(resolution: String, hdTextures: String, music: String) {
        resolutionButton.value = resolution
        hdButton.value = hdTextures
        musicButton.value = music
    }

    fun setReadingTitle(@StringRes title: Int) = readingTitle.setText(title)

    /** null: all games are ready */
    fun setHomeMessage(message: String?) {
        homeMessage.text = message
        homeStates.visibility = if (message == null) View.VISIBLE else View.INVISIBLE
    }

    fun setDiscKnown(known: Boolean) =
        discLabel.setText(if (known) R.string.prime_home_disc_checked else R.string.prime_home_no_disc)

    fun setBattery(level: Int) {
        battery.level = level
        batteryLabel.text = context.getString(R.string.prime_recomp_percent, level)
    }

    /** progress: NativeLibrary.GetPrimeRecompProgress; null: all done */
    fun setProgress(progress: IntArray?) {
        val ready = context.getString(R.string.prime_home_ready)
        if (progress == null) {
            percent.setTextIfNew(context.getString(R.string.prime_recomp_percent, 100))
            timeLeft.setTextIfNew(ready)
            for (row in preparingRows)
                row.show(1f, ready)
            return
        }
        val game = progress[0]
        val seconds = progress[3]
        val waiting = progress[5]
        percent.setTextIfNew(
            context.getString(R.string.prime_recomp_percent, (progress[1] * 100 / maxOf(progress[2], 1)).coerceIn(0, 99))
        )
        timeLeft.setTextIfNew(
            when {
                seconds < 0 -> context.getString(R.string.prime_home_time_unknown)
                seconds < 60 -> context.getString(R.string.prime_home_time_soon)
                else -> {
                    val minutes = (seconds + 30) / 60
                    context.resources.getQuantityString(R.plurals.prime_home_time_minutes, minutes, minutes)
                }
            }
        )
        for ((i, row) in preparingRows.withIndex()) {
            if (i == game) {
                val part = (progress[6].toFloat() / maxOf(progress[7], 1)).coerceIn(0f, .99f)
                row.show(part, context.getString(R.string.prime_recomp_percent, (part * 100).toInt()))
            } else if ((waiting shr i) and 1 != 0) {
                row.show(0f, context.getString(R.string.prime_home_waiting))
            } else {
                row.show(1f, ready)
            }
        }
    }

    /** After each step of the sequence */
    fun update(s: HomeScene, f: SceneFrame) {
        // (a page goes with the pane it was opened from: it fades out with it, should the screen go elsewhere)
        val main = maxOf(s.discAlpha, s.homeAlpha)
        val open = page != Page.MAIN
        showPane(discPane, if (open) 0.0 else s.discAlpha, discButton)
        showPane(readingPane, s.readingAlpha, null)
        showPane(preparingPane, s.preparingAlpha, null)
        showPane(homePane, if (open) 0.0 else s.homeAlpha, playButton)
        showPane(settingsPane, if (page == Page.SETTINGS) main else 0.0, resolutionButton)
        showPane(aboutPane, if (page == Page.ABOUT) main else 0.0, aboutBack)
        selectHint.alpha = main.toFloat()
        backHint.visibility = if (open) View.VISIBLE else View.GONE
        backHint.alpha = main.toFloat()
        backHint.isEnabled = open && main > USABLE
        scanHint.alpha = if (open) 0f else s.homeAlpha.toFloat()
        scanHint.isEnabled = !open && s.homeAlpha > USABLE
        keepOpenHint.alpha = s.preparingAlpha.toFloat()
        homeMessage.alpha = if (open) 0f else s.homeAlpha.toFloat()
        bars.alpha = s.barsAlpha.toFloat()
        veil.alpha = s.veilAlpha.toFloat()
        black.alpha = f.black
        val lab = f as? LabSequence.Frame
        tags.show(lab?.tags.orEmpty())
        white.show(lab?.white ?: 0f, lab?.whiteX ?: 0f, lab?.whiteY ?: 0f)
    }

    private fun showPane(pane: ViewGroup, alpha: Double, first: View?) {
        pane.alpha = alpha.toFloat()
        pane.visibility = if (alpha > .01) View.VISIBLE else View.INVISIBLE
        val usable = if (alpha > USABLE) ViewGroup.FOCUS_AFTER_DESCENDANTS else ViewGroup.FOCUS_BLOCK_DESCENDANTS
        if (pane.descendantFocusability == usable)
            return
        if (usable == ViewGroup.FOCUS_BLOCK_DESCENDANTS)
            pane.findFocus()?.clearFocus()
        pane.descendantFocusability = usable
        if (usable == ViewGroup.FOCUS_AFTER_DESCENDANTS) {
            val back = focusOnReturn?.takeIf { it.isInside(pane) }
            if (back != null)
                focusOnReturn = null
            (back ?: first)?.requestFocus()
        }
    }

    // ---- the parts

    /** A button's letter in a circle, and what it does */
    private fun hint(key: String, @StringRes label: Int) = LinearLayout(context).apply {
        gravity = Gravity.CENTER_VERTICAL
        addView(text(key, 14, Ink.KEY, strong).apply {
            gravity = Gravity.CENTER
            background = GradientDrawable().apply {
                shape = GradientDrawable.OVAL
                setColor(TEXT)
                keys.add(this)
            }
        }, LinearLayout.LayoutParams(px(24), px(24)).apply { marginEnd = px(8) })
        addView(text(context.getString(label), 15))
    }

    private fun title() = text(context.getString(R.string.prime_home_title), 36, weight = strong).apply {
        letterSpacing = -.01f
        setLineHeight(px(38))
        isAccessibilityHeading = true
    }

    private fun heading(s: String) = text(s, 20, weight = strong).apply { isAccessibilityHeading = true }

    private fun menu(first: MenuButton) = LinearLayout(context).apply {
        orientation = LinearLayout.VERTICAL
        clipChildren = false
        addView(first, LinearLayout.LayoutParams(px(232), px(58)))
        val settings = MenuButton(false)
        settings.setUp(R.string.prime_home_settings, false) { actions.onSettings(settings) }
        val about = MenuButton(false)
        about.setUp(R.string.prime_home_about, false) { actions.onAbout(about) }
        for (button in listOf(settings, about))
            addView(button, LinearLayout.LayoutParams(px(232), px(48)).apply { topMargin = px(6) })
    }

    private fun button(@StringRes label: Int, action: () -> Unit) = MenuButton(false).apply { setUp(label, false, action) }

    /** Buttons under each other, of one size */
    private fun column(width: Int, height: Int, gap: Int, vararg buttons: MenuButton) = LinearLayout(context).apply {
        orientation = LinearLayout.VERTICAL
        clipChildren = false
        for ((i, b) in buttons.withIndex())
            addView(b, LinearLayout.LayoutParams(px(width), px(height)).apply { topMargin = if (i == 0) 0 else px(gap) })
    }

    private fun rows(rows: List<GameRow>) = LinearLayout(context).apply {
        orientation = LinearLayout.VERTICAL
        for (r in rows)
            addView(r.view, LinearLayout.LayoutParams(px(262), px(40)).apply { bottomMargin = px(7) })
    }

    private fun pane(gap: Int, vararg children: View) = LinearLayout(context).apply {
        orientation = LinearLayout.VERTICAL
        clipChildren = false
        visibility = View.INVISIBLE
        descendantFocusability = ViewGroup.FOCUS_BLOCK_DESCENDANTS
        for ((i, child) in children.withIndex())
            addView(
                child, LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT)
                    .apply { topMargin = if (i == 0) 0 else px(gap) }
            )
    }

    private fun text(s: String, size: Int, ink: Ink = Ink.TEXT, weight: Typeface = regular) = TextView(context).also {
        style(it, size, ink, weight)
        it.text = s
    }

    private fun style(v: TextView, size: Int, ink: Ink, weight: Typeface) {
        v.setTextSize(TypedValue.COMPLEX_UNIT_PX, px(size).toFloat())
        paint(v, ink)
        v.typeface = weight
        v.includeFontPadding = false
    }

    private fun paint(v: TextView, ink: Ink) {
        inks[v] = ink
        v.setTextColor(ink.color)
    }

    private fun place(where: Int, side: Int, edge: Int) = FrameLayout.LayoutParams(
        FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT, where
    ).apply {
        marginStart = px(side)
        marginEnd = px(side)
        topMargin = px(edge)
        bottomMargin = px(edge)
    }

    /** A game's ring (lit as far as it is ready), name and state */
    private inner class GameRow(@StringRes name: Int) {
        private val ring = RingView(context).also(drawn::add)
        private val state = text("", 14, Ink.QUIET).apply { fontFeatureSettings = "tnum" }
        val view = LinearLayout(context).apply {
            gravity = Gravity.CENTER_VERTICAL
            addView(ring, LinearLayout.LayoutParams(px(34), px(34)).apply { marginEnd = px(12) })
            addView(LinearLayout(context).apply {
                orientation = LinearLayout.VERTICAL
                addView(text(context.getString(name), 16, weight = strong))
                addView(state)
            })
        }

        fun show(part: Float, label: String) {
            ring.part = part
            state.setTextIfNew(label)
        }
    }

    private inner class MenuButton(private val primary: Boolean) : TextView(context) {
        private val outline = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            style = Paint.Style.STROKE
            strokeWidth = px(3).toFloat()
        }
        private val shape = GradientDrawable()
        private val fill = Paint(Paint.ANTI_ALIAS_FLAG)
        private val arrow = Path()
        private var showArrow = false

        /** A setting's value, on the right */
        var value: String? = null
            set(v) {
                field = v
                contentDescription = if (v == null) null else "$text, $v"
                invalidate()
            }

        init {
            style(this, if (primary) 23 else 18, if (primary) Ink.ON_ACCENT else Ink.TEXT, strong)
            menuButtons.add(this)
            gravity = Gravity.CENTER_VERTICAL
            setPadding(px(18), 0, px(18), 0)
            isFocusable = true
            isFocusableInTouchMode = true // the app was opened with a tap: A must work at once all the same
            isClickable = true
            defaultFocusHighlightEnabled = false
            if (primary) {
                background = shape.apply {
                    setColor(ACCENT)
                    val small = px(4).toFloat()
                    val large = px(18).toFloat()
                    cornerRadii = floatArrayOf(small, small, large, large, small, small, small, small)
                }
            }
        }

        fun recolor() {
            shape.setColor(ACCENT)
            invalidate()
        }

        fun setUp(@StringRes label: Int, withArrow: Boolean, action: () -> Unit) {
            setText(label)
            showArrow = withArrow
            // (a pane that is fading in or out does nothing)
            setOnClickListener { if ((parent.parent as View).alpha > USABLE) action() }
            invalidate()
        }

        @SuppressLint("ClickableViewAccessibility") // (the click itself stays the system's)
        override fun onTouchEvent(event: MotionEvent): Boolean {
            // else the first tap would only move the focus here
            if (event.actionMasked == MotionEvent.ACTION_DOWN)
                requestFocus()
            return super.onTouchEvent(event)
        }

        override fun getAccessibilityClassName(): CharSequence = android.widget.Button::class.java.name

        override fun drawableStateChanged() {
            super.drawableStateChanged()
            alpha = if (isPressed) .75f else 1f
            invalidate()
        }

        override fun onDraw(canvas: Canvas) {
            super.onDraw(canvas)
            val u = UNIT.toFloat()
            if (!primary) {
                fill.color = if (isFocused) ACCENT else faint(QUIET, 0x66)
                canvas.drawRect(0f, 0f, 3 * u, height.toFloat(), fill)
            }
            value?.let {
                val p = paint
                val color = p.color
                p.color = QUIET
                canvas.drawText(it, width - px(18) - p.measureText(it), baseline.toFloat(), p)
                p.color = color
            }
            if (showArrow) {
                val x = width - 36 * u
                val y = height / 2 - 10 * u
                arrow.rewind()
                arrow.moveTo(x + 2 * u, y + 2 * u)
                arrow.lineTo(x + 16 * u, y + 10 * u)
                arrow.lineTo(x + 2 * u, y + 18 * u)
                arrow.close()
                fill.color = ON_ACCENT
                canvas.drawPath(arrow, fill)
            }
            if (isFocused) {
                outline.color = TEXT
                val d = 4.5f * u
                canvas.drawRoundRect(-d, -d, width + d, height + d, 8 * u, 8 * u, outline)
            }
        }
    }

    companion object {
        /** How visible a pane must be to react */
        const val USABLE = .6f

        /** By LoadProgress.game (AotCore.h) */
        private val GAMES = listOf(
            R.string.prime_home_game_menu, R.string.prime_home_game_1, R.string.prime_home_game_2, R.string.prime_home_game_3
        )

        private const val SETTINGS_WIDTH = 300
        private const val ABOUT_WIDTH = 330

        private fun View.isInside(group: ViewGroup): Boolean {
            var p = parent
            while (p != null) {
                if (p === group) return true
                p = p.parent
            }
            return false
        }

        private fun TextView.setTextIfNew(s: String) {
            if (text.toString() != s)
                text = s
        }

        /** Oxanium if the app has it, else the system's */
        private fun font(context: Context, weight: Int): Typeface {
            val has = try {
                context.assets.open("fonts/Oxanium.ttf").close()
                true
            } catch (_: IOException) {
                false
            }
            val own = if (has) Typeface.Builder(context.assets, "fonts/Oxanium.ttf").setFontVariationSettings("'wght' $weight")
                .setWeight(weight).build() else null
            return own ?: Typeface.create(Typeface.SANS_SERIF, weight, false)
        }

        private fun veilDrawable(): Drawable {
            fun shade(where: GradientDrawable.Orientation, vararg stops: Pair<Float, Float>) = GradientDrawable().apply {
                orientation = where
                setColors(
                    stops.map { faint(palette.veil, (it.second * 255).toInt()) }.toIntArray(), stops.map { it.first }.toFloatArray()
                )
            }
            return LayerDrawable(
                arrayOf(
                    shade(GradientDrawable.Orientation.TOP_BOTTOM, 0f to .6f, .12f to 0f, 1f to 0f),
                    shade(GradientDrawable.Orientation.BOTTOM_TOP, 0f to .82f, .16f to 0f, 1f to 0f),
                    shade(GradientDrawable.Orientation.LEFT_RIGHT, 0f to .92f, .24f to .78f, .42f to 0f, 1f to 0f)
                )
            )
        }
    }
}

private class RingView(context: Context) : View(context) {
    var part = 0f
        set(value) {
            if (field != value) {
                field = value
                invalidate()
            }
        }

    private fun stroke(width: Float) = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeWidth = width * UNIT
    }

    private val dark = stroke(5f).apply {
        pathEffect = DashPathEffect(floatArrayOf(3.1f * UNIT, 1f * UNIT), 0f)
    }
    private val lit = stroke(5f)
    private val tick = stroke(2.4f)
    private val tickPath = Path().apply {
        moveTo(12f * UNIT, 17.5f * UNIT)
        lineTo(15.4f * UNIT, 20.9f * UNIT)
        lineTo(22f * UNIT, 13.9f * UNIT)
    }

    override fun onDraw(canvas: Canvas) {
        val a = 4f * UNIT
        val b = 30f * UNIT
        dark.color = faint(QUIET, 0x38)
        tick.color = RING
        canvas.drawOval(a, a, b, b, dark)
        lit.color = if (part >= 1) RING else TEXT
        if (part > 0)
            canvas.drawArc(a, a, b, b, -90f, 360 * part, false, lit)
        if (part >= 1)
            canvas.drawPath(tickPath, tick)
    }
}

private class BatteryView(context: Context) : View(context) {
    var level = 0
        set(value) {
            field = value
            invalidate()
        }
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)

    override fun onDraw(canvas: Canvas) {
        val u = UNIT.toFloat()
        paint.color = TEXT
        paint.style = Paint.Style.STROKE
        paint.strokeWidth = 1.5f * u
        canvas.drawRoundRect(.75f * u, .75f * u, 23.75f * u, 13.25f * u, 3 * u, 3 * u, paint)
        paint.style = Paint.Style.FILL
        canvas.drawRoundRect(3 * u, 3 * u, (3 + 18.5f * level / 100) * u, 11 * u, u, u, paint)
        canvas.drawRect(25.5f * u, 4.5f * u, 27.5f * u, 9.5f * u, paint)
    }
}

/** Field lab's scan: a ring on each creature, a line to its name (design/enemy/lab.html) */
private class TagView(context: Context, private val font: Typeface) : View(context) {
    private var tags = emptyList<LabSequence.Tag>()
    private val names = listOf(
        R.string.prime_home_tag_pirate, R.string.prime_home_tag_metroid, R.string.prime_home_tag_parasite,
        R.string.prime_home_tag_parasite
    ).map(context::getString)
    private val line = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeWidth = 1.2f * UNIT
    }
    private val fill = Paint(Paint.ANTI_ALIAS_FLAG)
    private val label = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        typeface = font
        textSize = 14f * UNIT
    }
    private val box = RectF()
    private val corners = Path()

    fun show(now: List<LabSequence.Tag>) {
        if (now.isEmpty() && tags.isEmpty())
            return
        tags = now
        visibility = if (now.isEmpty()) INVISIBLE else VISIBLE
        invalidate()
    }

    override fun onDraw(canvas: Canvas) {
        val u = UNIT.toFloat()
        for (t in tags) {
            val alpha = (t.alpha * 255).toInt().coerceIn(0, 255)
            if (alpha == 0) continue
            line.color = faint(0x7fe0ff, alpha)
            canvas.drawCircle(t.x * u, t.y * u, (12 + (3.5f - 12) * t.drawn) * u, line)
            canvas.drawLine(t.x * u, t.y * u, (t.x + (t.labelX - t.x) * t.drawn) * u, (t.y + (t.labelY - t.y) * t.drawn) * u, line)
            val name = names[t.name]
            val w = label.measureText(name) + 20 * u
            val h = 14 * u * 1.4f + 8 * u
            box.set(t.labelX * u - w / 2, t.labelY * u - h, t.labelX * u + w / 2, t.labelY * u)
            val small = 3 * u
            val large = 9 * u
            corners.rewind()
            corners.addRoundRect(box, floatArrayOf(small, small, large, large, small, small, small, small), Path.Direction.CW)
            fill.style = Paint.Style.FILL
            fill.color = Color.argb(alpha * 88 / 100, 4, 20, 30)
            canvas.drawPath(corners, fill)
            fill.style = Paint.Style.STROKE
            fill.strokeWidth = u
            fill.color = faint(0x4b90ab, alpha)
            canvas.drawPath(corners, fill)
            label.color = faint(0xeaf7fb, alpha)
            val m = label.fontMetrics
            canvas.drawText(name, box.left + 10 * u, box.centerY() - (m.ascent + m.descent) / 2, label)
        }
    }
}

/** Field lab's shot: white from the muzzle out */
private class WhiteView(context: Context) : View(context) {
    private val paint = Paint()
    private var x = -1f
    private var y = -1f

    init {
        alpha = 0f
    }

    fun show(white: Float, atX: Float, atY: Float) {
        if (white == alpha && (white == 0f || (atX == x && atY == y)))
            return
        alpha = white
        visibility = if (white > 0) VISIBLE else INVISIBLE
        if (atX != x || atY != y) {
            x = atX
            y = atY
            invalidate()
        }
    }

    override fun onDraw(canvas: Canvas) {
        val u = UNIT.toFloat()
        val cx = x * u
        val cy = y * u
        val far = maxOf(
            Math.hypot(cx.toDouble(), cy.toDouble()), Math.hypot((width - cx).toDouble(), cy.toDouble()),
            Math.hypot(cx.toDouble(), (height - cy).toDouble()), Math.hypot((width - cx).toDouble(), (height - cy).toDouble())
        ).toFloat().coerceAtLeast(1f)
        paint.shader = RadialGradient(
            cx, cy, far, intArrayOf(Color.WHITE, Color.rgb(0xff, 0xf3, 0xe2), Color.rgb(0xff, 0xd9, 0xb0)),
            floatArrayOf(0f, .45f, 1f), Shader.TileMode.CLAMP
        )
        canvas.drawRect(0f, 0f, width.toFloat(), height.toFloat(), paint)
    }
}

/** Holds the stage, which is always 1920 x 1080 inside, and scales it to fit the screen */
class StageHolder(context: Context, private val stage: View) : ViewGroup(context) {
    init {
        setBackgroundColor(Color.BLACK)
        addView(stage)
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        stage.measure(
            MeasureSpec.makeMeasureSpec(SpecimenRenderer.WIDTH, MeasureSpec.EXACTLY),
            MeasureSpec.makeMeasureSpec(SpecimenRenderer.HEIGHT, MeasureSpec.EXACTLY)
        )
        setMeasuredDimension(MeasureSpec.getSize(widthMeasureSpec), MeasureSpec.getSize(heightMeasureSpec))
    }

    override fun onLayout(changed: Boolean, l: Int, t: Int, r: Int, b: Int) {
        stage.layout(0, 0, stage.measuredWidth, stage.measuredHeight)
        val scale = minOf(width.toFloat() / stage.width, height.toFloat() / stage.height)
        stage.pivotX = 0f
        stage.pivotY = 0f
        stage.scaleX = scale
        stage.scaleY = scale
        stage.translationX = (width - stage.width * scale) / 2
        stage.translationY = (height - stage.height * scale) / 2
    }
}
