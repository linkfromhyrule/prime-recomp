// SPDX-License-Identifier: GPL-2.0-or-later

package org.dolphinemu.dolphinemu.ui.specimen

import androidx.appcompat.app.AlertDialog
import android.widget.TextView
import android.widget.ScrollView
import android.graphics.Typeface
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageManager
import android.net.Uri
import android.opengl.GLSurfaceView
import android.os.BatteryManager
import android.os.Bundle
import android.provider.Settings
import android.view.Choreographer
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.view.WindowManager
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.Toast
import androidx.activity.OnBackPressedCallback
import androidx.activity.result.ActivityResultLauncher
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AppCompatActivity
import androidx.core.content.ContextCompat
import androidx.core.content.pm.ShortcutInfoCompat
import androidx.core.content.pm.ShortcutManagerCompat
import androidx.core.splashscreen.SplashScreen.Companion.installSplashScreen
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import androidx.core.content.edit
import androidx.lifecycle.lifecycleScope
import androidx.preference.PreferenceManager
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.dolphinemu.dolphinemu.NativeLibrary
import org.dolphinemu.dolphinemu.R
import org.dolphinemu.dolphinemu.activities.EmulationActivity
import org.dolphinemu.dolphinemu.features.settings.model.BooleanSetting
import org.dolphinemu.dolphinemu.features.settings.model.IntSetting
import org.dolphinemu.dolphinemu.features.settings.ui.MenuTag
import org.dolphinemu.dolphinemu.features.settings.ui.SettingsActivity
import org.dolphinemu.dolphinemu.fragments.AboutDialogFragment
import org.dolphinemu.dolphinemu.model.GameFile
import org.dolphinemu.dolphinemu.services.GameFileCacheManager
import org.dolphinemu.dolphinemu.ui.main.MainActivity
import org.dolphinemu.dolphinemu.ui.specimen.SpecimenSequence.State
import org.dolphinemu.dolphinemu.utils.PrimeCrashReport
import org.dolphinemu.dolphinemu.utils.AfterDirectoryInitializationRunner
import org.dolphinemu.dolphinemu.utils.DirectoryInitialization
import org.dolphinemu.dolphinemu.utils.PermissionsHandler
import org.dolphinemu.dolphinemu.utils.Analytics
import javax.microedition.khronos.egl.EGL10
import javax.microedition.khronos.egl.EGLConfig
import javax.microedition.khronos.egl.EGLDisplay

/**
 * Prime Recomp: the app's start screen. First the player chooses the disc, then the games are prepared here, then it starts them.
 * Dolphin's list of games (MainActivity) is still there, as a shortcut of the app's icon.
 *
 * Three designs: the first start and every preparation are Specimen; when all is ready at a start, Specimen, Skyward and Field lab
 * take turns.
 */
class HomeActivity : AppCompatActivity(), HomeInterface.Actions, Choreographer.FrameCallback {
    private val specimen = SpecimenSequence()
    private val skyward = SkywardSequence()
    private val lab = LabSequence()
    private var design = HomeDesign.SPECIMEN
    private val scene: HomeScene
        get() = when (design) {
            HomeDesign.SPECIMEN -> specimen
            HomeDesign.SKYWARD -> skyward
            HomeDesign.FIELD_LAB -> lab
        }

    /** The design before Android ended the screen */
    private var restoredDesign: HomeDesign? = null
    private var creatures = emptyMap<String, Creature>()

    /**
     * (asks for the directory only when it plays: the native library knows it once the directories are set up; until then the
     * answer is not a full path, and not kept)
     */
    private val sound by lazy {
        HomeSound(this) {
            soundDirectory ?: NativeLibrary.GetPrimeRecompSoundDirectory().takeIf { it.startsWith("/") }?.also { soundDirectory = it }
        }
    }
    private var soundDirectory: String? = null

    private lateinit var picture: GLSurfaceView
    private lateinit var renderer: HomeRenderer
    private lateinit var ui: HomeInterface

    private var resumed = false
    private var rendererReady = false
    private var lastFrame = 0L
    private var lastPoll = 0L

    /** It is known whether there is a disc */
    private var searched = false
    private var disc: String? = null
    private var begun = false

    /** [show] is loading a design's pictures */
    private var starting = false

    /** The result of the preparation that the screen has reacted to */
    private var handled: GamePreparation.Status? = null
    private var launched = false

    private val chooseDisc = registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri: Uri? ->
        if (uri != null) {
            contentResolver.takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION)
            AfterDirectoryInitializationRunner().runWithLifecycle(this) { check(uri.toString()) }
        }
    }

    private val chooseTextures = registerForActivityResult(ActivityResultContracts.OpenMultipleDocuments()) { uris: List<Uri> ->
        if (uris.isNotEmpty())
            AfterDirectoryInitializationRunner().runWithLifecycle(this) { TextureImport.start(this, uris) }
    }

    private val saves = SaveImport(this) { chooseSave.launch(arrayOf("*/*")) }
    private val chooseSave: ActivityResultLauncher<Array<String>> =
        registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri: Uri? ->
            if (uri != null)
                AfterDirectoryInitializationRunner().runWithLifecycle(this) { saves.chosen(uri) }
        }

    private val batteryReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context, intent: Intent) {
            val scale = intent.getIntExtra(BatteryManager.EXTRA_SCALE, 100).coerceAtLeast(1)
            ui.setBattery(intent.getIntExtra(BatteryManager.EXTRA_LEVEL, 0) * 100 / scale)
        }
    }

    private fun showCrashReport(report: PrimeCrashReport.Report) {
        AlertDialog.Builder(this)
            .setTitle(R.string.prime_crash_title)
            .setMessage(getString(R.string.prime_crash_last_run, report.reason))
            .setPositiveButton(R.string.prime_crash_share) { _, _ -> shareCrashReport(report) }
            .setOnCancelListener { PrimeCrashReport.seen() }
            .setNeutralButton(R.string.prime_crash_show) { _, _ ->
                PrimeCrashReport.seen()
                val text = TextView(this).apply {
                    this.text = report.text
                    typeface = Typeface.MONOSPACE
                    textSize = 11f
                    setTextIsSelectable(true)
                    val pad = (16 * resources.displayMetrics.density).toInt()
                    setPadding(pad, pad, pad, pad)
                }
                AlertDialog.Builder(this)
                    .setTitle(R.string.prime_crash_title)
                    .setView(ScrollView(this).apply { addView(text) })
                    .setPositiveButton(R.string.prime_crash_share) { _, _ -> shareCrashReport(report) }
                    .setNegativeButton(R.string.prime_crash_close, null)
                    .show()
            }
            .setNegativeButton(R.string.prime_crash_close) { _, _ -> PrimeCrashReport.seen() }
            .show()
    }

    private fun shareCrashReport(report: PrimeCrashReport.Report) {
        PrimeCrashReport.seen()
        val send = Intent(Intent.ACTION_SEND).apply {
            type = "text/plain"
            putExtra(Intent.EXTRA_SUBJECT, getString(R.string.prime_crash_title))
            putExtra(Intent.EXTRA_TEXT, report.text)
        }
        try {
            startActivity(Intent.createChooser(send, getString(R.string.prime_crash_share)))
        } catch (_: Exception) {
            Toast.makeText(this, R.string.prime_crash_no_share, Toast.LENGTH_LONG).show()
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        installSplashScreen()
        super.onCreate(savedInstanceState)
        WindowCompat.setDecorFitsSystemWindows(window, false)
        window.attributes.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES

        restoredDesign = savedInstanceState?.getString(KEY_SHOWN)?.let { n -> HomeDesign.entries.firstOrNull { it.name == n } }
        renderer = HomeRenderer(assets, onReady = {
            runOnUiThread {
                rendererReady = true
                begin()
            }
        }, onFailed = { d -> runOnUiThread { designFailed(d) } })
        picture = GLSurfaceView(this).apply {
            setEGLContextClientVersion(3)
            setEGLConfigChooser(::chooseConfig)
            preserveEGLContextOnPause = true
            holder.setFixedSize(HomeRenderer.WIDTH, HomeRenderer.HEIGHT)
            setRenderer(renderer)
            renderMode = GLSurfaceView.RENDERMODE_WHEN_DIRTY
        }
        val stage = FrameLayout(this)
        stage.addView(picture, FrameLayout.LayoutParams(HomeRenderer.WIDTH, HomeRenderer.HEIGHT))
        ui = HomeInterface(this, stage, this)
        setContentView(StageHolder(this, stage))
        hideSystemBars()
        // Prime Recomp: the last run ended badly (crash, frozen device): say so, with the report to read or send. Also when restored:
        // after a crash Android brings this screen back with its saved state (checkLastRun runs once per process).
        lifecycleScope.launch {
            val report = withContext(Dispatchers.IO) { PrimeCrashReport.checkLastRun(applicationContext) }
            if (report != null && !isFinishing)
                showCrashReport(report)
        }

        GamePreparation.creatures.observe(this) {
            creatures = it
            specimen.creature = it["metroid"]
            skyward.ridley = it["ridley"]?.let(::Skeleton)
            lab.setCreatures(it["pirate"]?.let(::Skeleton), it["parasite"]?.let(::Skeleton), it["metroid"]?.let(::Skeleton))
            renderer.setCreatures(it)
        }
        TextureImport.status.observe(this, ::showImport)
        GamePreparation.soundsMade.observe(this) { sound.filesMade() }
        sound.enabled = PreferenceManager.getDefaultSharedPreferences(this).getBoolean(KEY_MUSIC, true)
        addGameListShortcut()

        if (DirectoryInitialization.isWaitingForWriteAccess(this))
            PermissionsHandler.requestWritePermission(this)
        onBackPressedDispatcher.addCallback(this, closePage)
        // (Dolphin's question about usage statistics is not asked: they stay off)
        AfterDirectoryInitializationRunner().runWithLifecycle(this) {
            if (!BooleanSetting.MAIN_ANALYTICS_PERMISSION_ASKED.boolean)
                Analytics.firstAnalyticsAdd(false)
            showSettings()
            findDisc()
        }
    }

    /** Back closes a page; else the screen ends as usual */
    private val closePage = object : OnBackPressedCallback(false) {
        override fun handleOnBackPressed() = ui.closePage()
    }

    override fun onSaveInstanceState(outState: Bundle) {
        super.onSaveInstanceState(outState)
        if (begun)
            outState.putString(KEY_SHOWN, design.name)
    }

    override fun onStart() {
        super.onStart()
        // (the current state comes back at once; later changes go to the receiver)
        ContextCompat.registerReceiver(
            this, batteryReceiver, IntentFilter(Intent.ACTION_BATTERY_CHANGED), ContextCompat.RECEIVER_EXPORTED
        )?.let { batteryReceiver.onReceive(this, it) }
    }

    override fun onStop() {
        super.onStop()
        unregisterReceiver(batteryReceiver)
    }

    override fun onResume() {
        super.onResume()
        if (DirectoryInitialization.shouldStart(this))
            DirectoryInitialization.start(this)
        val still = Settings.Global.getFloat(contentResolver, Settings.Global.ANIMATOR_DURATION_SCALE, 1f) == 0f
        for (s in listOf(specimen, skyward, lab))
            s.still = still
        if (launched)
            backFromGame()
        // (they may have changed in Dolphin's settings)
        AfterDirectoryInitializationRunner().runWithLifecycle(this) { showSettings() }
        hideSystemBars()
        picture.onResume()
        sound.resume()
        resumed = true
        lastFrame = 0
        Choreographer.getInstance().postFrameCallback(this)
    }

    override fun onPause() {
        super.onPause()
        sound.pause()
        resumed = false
        Choreographer.getInstance().removeFrameCallback(this)
        picture.onPause()
    }

    override fun onDestroy() {
        super.onDestroy()
        sound.release()
        importWindow?.dialog?.dismiss()
        saves.close()
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        skipKey = KeyEvent.KEYCODE_UNKNOWN // (its release went elsewhere)
        if (!hasFocus)
            return
        hideSystemBars()
        // (a question of Dolphin's came up instead of the game, and the answer was no)
        if (launched && resumed)
            backFromGame()
    }

    private fun hideSystemBars() = WindowCompat.getInsetsController(window, window.decorView).run {
        systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
        hide(WindowInsetsCompat.Type.systemBars())
    }

    override fun onRequestPermissionsResult(requestCode: Int, permissions: Array<String>, grantResults: IntArray) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults)
        if (requestCode == PermissionsHandler.REQUEST_CODE_WRITE_PERMISSION) {
            if (grantResults.firstOrNull() == PackageManager.PERMISSION_DENIED)
                PermissionsHandler.setWritePermissionDenied()
            DirectoryInitialization.start(this)
        }
    }

    // ---- the disc

    /** The one chosen here, else one from Dolphin's list of games */
    private fun findDisc() {
        lifecycleScope.launch {
            val chosen = GamePreparation.chosenDisc(this@HomeActivity)
            var found = chosen?.takeIf { gameIdOf(it) == TRILOGY }
            if (found == null) {
                GameFileCacheManager.startLoad()
                found = trilogyInList()
            }
            if (found == null) {
                GameFileCacheManager.startRescan()
                found = trilogyInList()
            }
            if (found != null)
                withContext(Dispatchers.IO) { GamePreparation.loadCreatures() }
            if (begun)
                return@launch // (a disc was chosen meanwhile)
            if (found == null && chosen != null)
                ui.showDiscPane(getString(R.string.prime_home_disc_gone), false)
            disc = found
            searched = true
            begin()
        }
    }

    private suspend fun trilogyInList(): String? {
        while (GameFileCacheManager.isLoadingOrRescanning())
            delay(30)
        return GameFileCacheManager.getGameFileByGameId(TRILOGY)?.getPath()
    }

    private suspend fun gameIdOf(path: String) = withContext(Dispatchers.IO) { GameFile.parse(path)?.getGameId() }

    /** Once the picture and the disc are there */
    private fun begin() {
        if (begun || !rendererReady || !searched)
            return
        begun = true
        ui.setDiscKnown(disc != null)
        val path = disc
        val before = GamePreparation.status.value
        when {
            path == null -> show(HomeDesign.SPECIMEN) { specimen.go(State.DISC) }

            // a disc not chosen in the picker (Dolphin's game list, or chosen before this check existed): its code is checked once too
            !GamePreparation.codeChecked(this, path) -> show(HomeDesign.SPECIMEN) { check(path) }

            before?.path == path && before.result == GamePreparation.Result.READY -> {
                handled = before
                show(nextDesign()) { scene.go(State.HOME) }
            }

            // the screen is ready at once; should something be missing after all, it changes to Specimen's preparing screen
            GamePreparation.wasReady(this, path) -> show(nextDesign()) {
                scene.go(State.LATER)
                GamePreparation.start(this, path)
            }

            else -> show(HomeDesign.SPECIMEN) { prepare(path, R.string.prime_recomp_checking_all) }
        }
    }

    /**
     * Changes to a design once its pictures are loaded (they take a moment, which would be missing from the entrance). Until then its
     * sequence stands still and takes no input.
     */
    private fun show(d: HomeDesign, then: () -> Unit) {
        design = d
        starting = true
        ui.setDesign(d)
        PreferenceManager.getDefaultSharedPreferences(this).edit { putString(KEY_SHOWN, d.name) }
        picture.queueEvent {
            renderer.prepare(d)
            runOnUiThread { shown(d, then) }
        }
    }

    /** [show]'s design d is loaded */
    private fun shown(d: HomeDesign, then: () -> Unit) {
        if (isDestroyed)
            return
        if (design != d) {
            // it became Specimen meanwhile (designFailed, check): wait for those pictures too (prepared on the same thread, before this)
            val now = design
            picture.queueEvent { runOnUiThread { shown(now, then) } }
            return
        }
        starting = false
        sound.play(design)
        then()
    }

    /** All is ready: the design after the last one shown (or the one before Android ended the screen), if its creatures are there */
    private fun nextDesign(): HomeDesign {
        val next = restoredDesign ?: run {
            val last = PreferenceManager.getDefaultSharedPreferences(this).getString(KEY_SHOWN, null)
            val all = HomeDesign.entries
            all[((all.indexOfFirst { it.name == last }) + 1).mod(all.size)]
        }
        return if (next.creatures.all(creatures::containsKey)) next else HomeDesign.SPECIMEN
    }

    /** Skyward's or Field lab's pictures could not be loaded: Specimen instead (in [show], its `then` starts it) */
    private fun designFailed(d: HomeDesign) {
        if (d != design || d == HomeDesign.SPECIMEN || (!starting && scene.state == State.PLAY))
            return
        val wasStarting = starting
        useSpecimen()
        if (!wasStarting)
            specimen.go(State.HOME)
    }

    /** Disc, reading, preparing: only Specimen has those */
    private fun useSpecimen() {
        if (design == HomeDesign.SPECIMEN)
            return
        design = HomeDesign.SPECIMEN
        ui.setDesign(design)
        sound.play(design)
        picture.queueEvent { renderer.prepare(HomeDesign.SPECIMEN) }
    }

    private fun check(path: String) {
        // (also if Android ended the app while the player was choosing)
        begun = true
        ui.closePage()
        ui.setReadingTitle(R.string.prime_home_reading)
        useSpecimen()
        specimen.go(State.READING)
        lifecycleScope.launch {
            val id = gameIdOf(path)
            if (id == TRILOGY) {
                // A modified disc (mod, randomizer): said once, when it is chosen; the player decides
                val code = withContext(Dispatchers.IO) { NativeLibrary.CheckPrimeRecompDiscCode(path) }
                val accept = {
                    if (code != DISC_CODE_UNREADABLE) // (unreadable: preparing says why, and the next start checks again)
                        GamePreparation.setCodeChecked(this@HomeActivity, path)
                    GamePreparation.setChosenDisc(this@HomeActivity, path)
                    disc = path
                    ui.setDiscKnown(true)
                    prepare(path, R.string.prime_home_reading)
                }
                if (code == DISC_CODE_MODIFIED) {
                    AlertDialog.Builder(this@HomeActivity)
                        .setTitle(R.string.prime_home_modified_title)
                        .setMessage(R.string.prime_home_modified_text)
                        .setCancelable(false)
                        .setPositiveButton(R.string.prime_home_modified_continue) { _, _ -> accept() }
                        .setNegativeButton(R.string.prime_home_choose_disc) { _, _ ->
                            ui.showDiscPane(getString(R.string.prime_home_modified_other), false)
                            specimen.endReading(State.DISC)
                            onChooseDisc()
                        }
                        .show()
                } else {
                    accept()
                }
            } else {
                val message = when {
                    id.isNullOrEmpty() -> R.string.prime_home_not_a_disc
                    id.startsWith("R3M") -> R.string.prime_home_other_region
                    else -> R.string.prime_home_other_game
                }
                ui.showDiscPane(getString(message), false)
                specimen.endReading(State.DISC)
            }
        }
    }

    // ---- preparing

    private fun prepare(path: String, title: Int) {
        ui.closePage()
        ui.setReadingTitle(title)
        useSpecimen()
        if (specimen.state != State.READING)
            specimen.go(State.READING)
        GamePreparation.start(this, path)
    }

    private fun followPreparation() {
        val status = GamePreparation.status.value ?: return
        val result = status.result
        if (result == null) {
            val progress = NativeLibrary.GetPrimeRecompProgress()
            // (no total: nothing had to be compiled so far)
            if (progress[0] < 0 || progress[2] <= 0 || scene.state == State.PLAY)
                return
            ui.setProgress(progress)
            GamePreparation.keepRunning(this)
            specimen.progress = (progress[1].toDouble() / progress[2]).coerceIn(0.0, .99)
            if (scene.state == State.HOME || scene.state == State.LATER) {
                useSpecimen()
                specimen.go(State.PREPARING)
            } else if (specimen.state == State.READING) {
                specimen.endReading(State.PREPARING)
            }
            return
        }
        if (status === handled)
            return
        handled = status
        when (result) {
            GamePreparation.Result.READY, GamePreparation.Result.COMPILE_ERROR -> {
                ui.setHomeMessage(if (result == GamePreparation.Result.READY) null else getString(R.string.prime_home_not_all))
                ui.setProgress(null)
                specimen.progress = 1.0
                if (design == HomeDesign.SPECIMEN && specimen.state == State.READING)
                    specimen.endReading(State.ENTER)
            }

            // a game was started past this screen, which then did the work itself: look again
            GamePreparation.Result.CANCELLED -> GamePreparation.start(this, status.path)
            GamePreparation.Result.NO_STORAGE -> showProblem(
                if (status.storageShortMB > 0)
                    getString(R.string.prime_home_storage_short, status.storageShortMB)
                else
                    getString(R.string.prime_home_no_storage),
                true
            )
            GamePreparation.Result.READ_ERROR -> showProblem(R.string.prime_home_read_error, false)
            GamePreparation.Result.NOT_TRILOGY -> showProblem(R.string.prime_home_not_a_disc, false)
        }
    }

    private fun showProblem(message: Int, retry: Boolean) = showProblem(getString(message), retry)

    private fun showProblem(message: String, retry: Boolean) {
        if (scene.state == State.PLAY)
            return
        ui.showDiscPane(message, retry)
        useSpecimen()
        specimen.endReading(State.DISC)
    }

    // ---- each picture

    override fun doFrame(time: Long) {
        if (!resumed)
            return
        val scene = scene
        if (scene.still)
            Choreographer.getInstance().postFrameCallbackDelayed(this, 100)
        else
            Choreographer.getInstance().postFrameCallback(this)
        // 60 pictures per second are enough on a faster screen too
        if (time - lastFrame < 10_000_000)
            return
        val dt = if (lastFrame == 0L) 0.0 else ((time - lastFrame) / 1e9).coerceAtMost(.05)
        // (the sound's fades in real time, also when the pictures come slower: still screen, animations off)
        val soundDt = if (lastFrame == 0L) 0f else ((time - lastFrame) / 1e9f).coerceAtMost(.25f)
        lastFrame = time
        // the game's own sound takes over: out with the white flash
        sound.setQuiet(scene.state == State.PLAY)
        sound.update(soundDt)
        if (begun && time - lastPoll > 250_000_000) {
            lastPoll = time
            followPreparation()
        }
        if (!starting)
            scene.advance(dt)
        scene.hearing.begin()
        val frame = scene.frame()
        sound.hear(scene.hearing)
        picture.pivotX = HomeRenderer.WIDTH * frame.pivotX
        picture.pivotY = HomeRenderer.HEIGHT * frame.pivotY
        picture.scaleX = frame.zoom
        picture.scaleY = frame.zoom
        ui.update(scene, frame)
        closePage.isEnabled = ui.page != HomeInterface.Page.MAIN
        renderer.frame = frame
        picture.requestRender()

        val busy = scene.state == State.PREPARING || scene.state == State.READING || TextureImport.busy
        val kept = window.attributes.flags and WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON != 0
        if (busy && !kept)
            window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        else if (!busy && kept)
            window.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)

        importWindow?.show(TextureImport.progress)

        val path = disc
        // (the game before may still be ending: the picture stays black until then)
        if (scene.playDone && !launched && path != null && EmulationActivity.canLaunch) {
            launched = true
            EmulationActivity.launch(this, path, false)
            @Suppress("DEPRECATION")
            overridePendingTransition(0, 0)
        }
    }

    private fun backFromGame() {
        launched = false
        scene.go(State.HOME, false)
    }

    // ---- input

    override fun dispatchTouchEvent(event: MotionEvent): Boolean {
        if (event.actionMasked == MotionEvent.ACTION_DOWN && skipEntrance())
            return true
        return super.dispatchTouchEvent(event)
    }

    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        if (event.action == KeyEvent.ACTION_DOWN && event.keyCode in SKIP_KEYS && skipEntrance()) {
            skipKey = event.keyCode
            return true
        }
        if (event.action == KeyEvent.ACTION_DOWN && event.repeatCount == 0)
            skipKey = KeyEvent.KEYCODE_UNKNOWN
        // the rest of that press must not push the button that is there now
        if (event.keyCode == skipKey && skipKey != KeyEvent.KEYCODE_UNKNOWN) {
            if (event.action == KeyEvent.ACTION_UP)
                skipKey = KeyEvent.KEYCODE_UNKNOWN
            return true
        }
        if (event.keyCode == KeyEvent.KEYCODE_BUTTON_B && ui.page != HomeInterface.Page.MAIN) {
            if (event.action == KeyEvent.ACTION_DOWN && event.repeatCount == 0)
                ui.closePage()
            return true
        }
        if (event.keyCode == KeyEvent.KEYCODE_BUTTON_X && design == HomeDesign.FIELD_LAB) {
            if (event.action == KeyEvent.ACTION_DOWN && event.repeatCount == 0)
                onScan()
            return true
        }
        return super.dispatchKeyEvent(event)
    }

    private var skipKey = KeyEvent.KEYCODE_UNKNOWN

    /**
     * A press skips what is left of the entrance, but only while its menu cannot be used yet: once the menu is there (it fades in
     * before the entrance ends), the press goes to its button.
     */
    private fun skipEntrance() =
        !starting && maxOf(scene.homeAlpha, scene.discAlpha) <= HomeInterface.USABLE && scene.skip()

    override fun onChooseDisc() = chooseDisc.launch(arrayOf("*/*"))

    override fun onRetry() {
        disc?.let { prepare(it, R.string.prime_recomp_checking_all) }
    }

    override fun onPlay() {
        if (starting || disc == null)
            return
        // (Play is there before the entrance has ended)
        if (scene.state != State.HOME)
            scene.skip()
        if (scene.state == State.HOME)
            scene.go(State.PLAY)
    }

    override fun onScan() {
        if (design == HomeDesign.FIELD_LAB && !starting)
            lab.scan()
    }

    override fun onSettings(from: View) = AfterDirectoryInitializationRunner().runWithLifecycle(this) {
        showSettings()
        ui.openPage(HomeInterface.Page.SETTINGS, from)
    }

    override fun onAbout(from: View) = ui.openPage(HomeInterface.Page.ABOUT, from)

    // ---- the settings page

    override fun onResolution() = changeSettings {
        val now = IntSetting.GFX_EFB_SCALE.int
        val next = if (now in 1 until MAX_SCALE) now + 1 else 1
        IntSetting.GFX_EFB_SCALE.setInt(it, next)
        // (even scales: some Prime 3 objects cannot be scanned from a distance; GraphicsSettings.cpp)
        if (next % 2 == 0)
            Toast.makeText(this, R.string.prime_home_resolution_even, Toast.LENGTH_LONG).show()
    }

    override fun onMusic() {
        sound.enabled = !sound.enabled
        PreferenceManager.getDefaultSharedPreferences(this).edit { putBoolean(KEY_MUSIC, sound.enabled) }
        showSettings()
    }

    override fun onHdTextures() = changeSettings {
        BooleanSetting.GFX_HIRES_TEXTURES.setBoolean(it, !BooleanSetting.GFX_HIRES_TEXTURES.boolean)
    }

    /** What to choose, then the picker */
    override fun onImportTextures() {
        AlertDialog.Builder(this)
            .setTitle(R.string.prime_home_import_textures)
            .setMessage(R.string.prime_textures_intro)
            .setPositiveButton(R.string.prime_textures_choose) { _, _ -> chooseTextures.launch(arrayOf("*/*")) }
            .setNegativeButton(R.string.cancel, null)
            .show()
    }

    /** The window of a running import */
    private class ImportWindow(val dialog: AlertDialog, private val bar: ProgressBar) {
        fun show(progress: Float) {
            bar.isIndeterminate = progress < 0
            bar.progress = (progress * bar.max).toInt()
        }
    }

    private var importWindow: ImportWindow? = null

    private fun showImport(status: TextureImport.Status?) {
        if (status == null)
            return
        if (status.message == null) {
            val window = importWindow ?: run {
                val bar = ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal).apply { max = 1000 }
                val side = (24 * resources.displayMetrics.density).toInt()
                val box = LinearLayout(this).apply {
                    setPadding(side, side / 2, side, 0)
                    addView(bar, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT))
                }
                val dialog = AlertDialog.Builder(this)
                    .setTitle(R.string.prime_textures_installing)
                    .setMessage("")
                    .setView(box)
                    .setCancelable(false)
                    .setNegativeButton(R.string.cancel) { _, _ -> TextureImport.cancel() }
                    .show()
                ImportWindow(dialog, bar).also { importWindow = it }
            }
            window.dialog.setMessage(
                if (status.count > 1) getString(R.string.prime_textures_of, status.name, status.number, status.count) else status.name
            )
            return
        }
        importWindow?.dialog?.dismiss()
        importWindow = null
        var message = status.message
        if (status.installed) {
            // (they were installed to be seen)
            changeSettings { BooleanSetting.GFX_HIRES_TEXTURES.setBoolean(it, true) }
            message += "\n\n" + getString(R.string.prime_textures_on)
        }
        AlertDialog.Builder(this)
            .setTitle(R.string.prime_home_import_textures)
            .setMessage(message)
            .setPositiveButton(R.string.ok) { _, _ -> TextureImport.seen() }
            .setOnCancelListener { TextureImport.seen() }
            .show()
    }

    override fun onImportSave() = AfterDirectoryInitializationRunner().runWithLifecycle(this) { saves.start() }

    override fun onControls() = AfterDirectoryInitializationRunner().runWithLifecycle(this) {
        SettingsActivity.launch(this, MenuTag.WIIMOTE_1)
    }

    override fun onCheckGames() {
        disc?.let { prepare(it, R.string.prime_recomp_checking_all) }
    }

    override fun onAdvanced() = AfterDirectoryInitializationRunner().runWithLifecycle(this) {
        SettingsActivity.launch(this, MenuTag.SETTINGS)
    }

    override fun onDolphinAbout() = AboutDialogFragment().show(supportFragmentManager, AboutDialogFragment.TAG)

    /** The license texts that come with the app (assets/licenses): pick one, then read it */
    override fun onLicenses() {
        val files = arrayOf("GPL-2.0.txt", "LLVM-LICENSE.txt", "Oxanium-OFL.txt")
        val names = resources.getStringArray(R.array.prime_home_license_names)
        AlertDialog.Builder(this)
            .setTitle(R.string.prime_home_licenses)
            .setItems(names) { _, which ->
                val body = try {
                    assets.open("licenses/" + files[which]).bufferedReader().use { it.readText() }
                } catch (_: Exception) {
                    getString(R.string.prime_home_license_missing)
                }
                val text = TextView(this).apply {
                    this.text = body
                    typeface = Typeface.MONOSPACE
                    textSize = 11f
                    setTextIsSelectable(true)
                    val pad = (16 * resources.displayMetrics.density).toInt()
                    setPadding(pad, pad, pad, pad)
                }
                AlertDialog.Builder(this)
                    .setTitle(names[which])
                    .setView(ScrollView(this).apply { addView(text) })
                    .setPositiveButton(R.string.prime_crash_close, null)
                    .show()
            }
            .setNegativeButton(R.string.prime_crash_close, null)
            .show()
    }

    /** Changes Dolphin's own settings (as its settings screen does), then shows them */
    private fun changeSettings(change: (org.dolphinemu.dolphinemu.features.settings.model.Settings) -> Unit) =
        AfterDirectoryInitializationRunner().runWithLifecycle(this) {
            org.dolphinemu.dolphinemu.features.settings.model.Settings().use {
                it.loadSettings()
                change(it)
                it.saveSettings()
            }
            showSettings()
        }

    private fun showSettings() {
        val scale = IntSetting.GFX_EFB_SCALE.int
        val resolution = when (scale) {
            0 -> getString(R.string.prime_home_resolution_auto)
            1 -> getString(R.string.prime_home_resolution_native)
            else -> getString(R.string.prime_home_resolution_scaled, scale, scale * 360)
        }
        val hd = getString(if (BooleanSetting.GFX_HIRES_TEXTURES.boolean) R.string.prime_home_on else R.string.prime_home_off)
        ui.setSettings(resolution, hd, getString(if (sound.enabled) R.string.prime_home_on else R.string.prime_home_off))
    }

    private fun addGameListShortcut() {
        val list = ShortcutInfoCompat.Builder(this, "game_list").setShortLabel(getString(R.string.prime_home_game_list))
            .setIntent(Intent(this, MainActivity::class.java).setAction(Intent.ACTION_VIEW)).build()
        ShortcutManagerCompat.setDynamicShortcuts(this, listOf(list))
    }

    /** Smooth edges if the device can, a depth buffer always */
    private fun chooseConfig(egl: EGL10, display: EGLDisplay): EGLConfig {
        for (samples in intArrayOf(4, 0)) {
            val wanted = intArrayOf(
                EGL10.EGL_RED_SIZE, 8, EGL10.EGL_GREEN_SIZE, 8, EGL10.EGL_BLUE_SIZE, 8, EGL10.EGL_DEPTH_SIZE, 24,
                EGL10.EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL10.EGL_SAMPLE_BUFFERS, if (samples > 0) 1 else 0,
                EGL10.EGL_SAMPLES, samples, EGL10.EGL_NONE
            )
            val configs = arrayOfNulls<EGLConfig>(1)
            val count = IntArray(1)
            if (egl.eglChooseConfig(display, wanted, configs, 1, count) && count[0] > 0)
                return configs[0]!!
        }
        throw IllegalArgumentException("No OpenGL ES 3 configuration")
    }

    companion object {
        private const val TRILOGY = "R3ME01"

        /** NativeLibrary.CheckPrimeRecompDiscCode: the game code differs from the original disc's */
        private const val DISC_CODE_MODIFIED = 1

        /** NativeLibrary.CheckPrimeRecompDiscCode: it could not be read (or has no known original) */
        private const val DISC_CODE_UNREADABLE = 2
        private const val KEY_SHOWN = "prime_home_design"
        private const val KEY_MUSIC = "prime_home_music"
        private const val EGL_OPENGL_ES3_BIT = 0x40

        /** Native, 2x (720p), 3x (1080p: the Thor's screen); more only in Dolphin's settings */
        private const val MAX_SCALE = 3
        private val SKIP_KEYS = setOf(
            KeyEvent.KEYCODE_BUTTON_A, KeyEvent.KEYCODE_BUTTON_B, KeyEvent.KEYCODE_BUTTON_START, KeyEvent.KEYCODE_DPAD_CENTER,
            KeyEvent.KEYCODE_ENTER, KeyEvent.KEYCODE_SPACE
        )
    }
}
