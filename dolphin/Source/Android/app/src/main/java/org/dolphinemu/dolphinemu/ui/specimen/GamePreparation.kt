// SPDX-License-Identifier: GPL-2.0-or-later

package org.dolphinemu.dolphinemu.ui.specimen

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.os.Handler
import android.os.Looper
import android.os.PowerManager
import android.os.Process
import androidx.core.content.ContextCompat
import androidx.core.content.edit
import androidx.lifecycle.LiveData
import androidx.lifecycle.MutableLiveData
import androidx.preference.PreferenceManager
import org.dolphinemu.dolphinemu.NativeLibrary
import java.io.File
import java.util.concurrent.atomic.AtomicInteger
import kotlin.concurrent.thread

/**
 * Prime Recomp: gets everything ready that comes from the player's disc: the creatures of the app's screens, and the compiled code of
 * the games. Belongs to the process, not to a screen: it goes on while the player is in the settings.
 */
object GamePreparation {
    /** As PrepareResult in AotCore.h */
    enum class Result { READY, CANCELLED, NOT_TRILOGY, READ_ERROR, NO_STORAGE, COMPILE_ERROR }

    class Status(
        val path: String,
        /** null: still at it */
        val result: Result?,
        /** NO_STORAGE found before it began: MB more needed */
        val storageShortMB: Int = 0
    )

    private const val KEY_DISC = "prime_recomp_disc"
    private const val KEY_READY = "prime_recomp_ready"
    private const val KEY_CODE_CHECKED = "prime_recomp_code_checked"

    private val mutableStatus = MutableLiveData<Status?>(null)

    /** null: nothing started yet */
    val status: LiveData<Status?> = mutableStatus

    private val mutableCreatures = MutableLiveData<Map<String, Creature>>(emptyMap())

    /** The creatures of the start screen's designs (HomeDesign.creatures) that could be read */
    val creatures: LiveData<Map<String, Creature>> = mutableCreatures

    private val soundChecks = AtomicInteger()
    private val mutableSoundsMade = MutableLiveData(0)

    /** Counts up each time the start screen's sound files have been made or checked (HomeSound plays what is there) */
    val soundsMade: LiveData<Int> = mutableSoundsMade

    /** The work goes on (set and cleared by its thread) */
    @Volatile
    var busy = false
        private set

    /** Main thread: counts the runs of [start], so that the end of one does not undo what a newer one set up */
    private var run = 0

    /** The run PreparationService was asked for (main thread) */
    private var serviceRun = -1

    /** Main thread: the service while it is in the foreground for the work (PreparationService sets it) */
    internal var service: PreparationService? = null

    /**
     * Main thread, while the app is in front: once compiling has begun (minutes; not for the quick check when all is there),
     * PreparationService keeps the process going should the player leave the app. It stops itself when the work is over.
     */
    fun keepRunning(context: Context) {
        if (busy && serviceRun != run) {
            serviceRun = run
            PreparationService.start(context.applicationContext)
        }
    }

    private var screenWatch: BroadcastReceiver? = null

    /**
     * Main thread. The work pauses while the screen is off (user, 2026-12-10: a closed Thor stops its fans, and the compile would
     * heat it up); the module in progress finishes first.
     */
    private fun watchScreen(app: Context, on: Boolean) {
        screenWatch?.let { app.unregisterReceiver(it) }
        screenWatch = null
        if (!on) {
            NativeLibrary.SetPrimeRecompPreparePaused(false)
            return
        }
        val receiver = object : BroadcastReceiver() {
            override fun onReceive(context: Context, intent: Intent) {
                when (intent.action) {
                    Intent.ACTION_SCREEN_OFF -> NativeLibrary.SetPrimeRecompPreparePaused(true)
                    Intent.ACTION_SCREEN_ON -> NativeLibrary.SetPrimeRecompPreparePaused(false)
                }
            }
        }
        ContextCompat.registerReceiver(
            app, receiver, IntentFilter().apply {
                addAction(Intent.ACTION_SCREEN_OFF)
                addAction(Intent.ACTION_SCREEN_ON)
            },
            ContextCompat.RECEIVER_NOT_EXPORTED
        )
        screenWatch = receiver
        NativeLibrary.SetPrimeRecompPreparePaused(!(app.getSystemService(Context.POWER_SERVICE) as PowerManager).isInteractive)
    }

    /** Main thread. Nothing happens if this disc is being prepared */
    fun start(context: Context, path: String) {
        val now = mutableStatus.value
        if (now != null && now.result == null)
            return
        val app = context.applicationContext
        mutableStatus.value = Status(path, null)
        busy = true
        val thisRun = ++run
        watchScreen(app, true)
        thread(name = "PrimeRecompPrepare") {
            // The screen keeps moving meanwhile. (10 and up would also keep the work off the fast cores.)
            Process.setThreadPriority(9)
            NativeLibrary.PreparePrimeRecompCreatures(path)
            loadCreatures()
            NativeLibrary.PreparePrimeRecompSounds(path)
            mutableSoundsMade.postValue(soundChecks.incrementAndGet())
            NativeLibrary.PreparePrimeRecompShaders(path)
            val result = Result.entries[NativeLibrary.PreparePrimeRecompGames(path)]
            PreferenceManager.getDefaultSharedPreferences(app).edit {
                if (result == Result.READY) putString(KEY_READY, readyMark(app, path)) else remove(KEY_READY)
            }
            val short = if (result == Result.NO_STORAGE) NativeLibrary.GetPrimeRecompStorageShortMB() else 0
            busy = false
            mutableStatus.postValue(Status(path, result, short))
            Handler(Looper.getMainLooper()).post {
                if (run != thisRun)
                    return@post // (a newer run has the screen watch and the service)
                watchScreen(app, false)
                serviceRun = -1
                // (one that has not reached onStartCommand yet sees busy false there, and stops itself)
                PreparationService.workDone()
            }
        }
    }

    /** From the files of an earlier start: those not read yet. Not on the main thread */
    @Synchronized
    fun loadCreatures() {
        val had = known
        val names = HomeDesign.entries.flatMap { it.creatures }.distinct().filter { it !in had }
        if (names.isEmpty())
            return
        val directory = NativeLibrary.GetPrimeRecompCreatureDirectory()
        val read = names.mapNotNull { name -> Creature.read(File(directory, "$name.phrm"))?.let { name to it } }
        if (read.isNotEmpty()) {
            known = had + read
            mutableCreatures.postValue(known)
        }
    }

    /** What [loadCreatures] has read (the LiveData's value may not have it yet) */
    private var known = emptyMap<String, Creature>()

    /** All was ready for this disc when this version of the app looked last */
    fun wasReady(context: Context, path: String) =
        PreferenceManager.getDefaultSharedPreferences(context).getString(KEY_READY, null) == readyMark(context, path)

    private fun readyMark(context: Context, path: String) =
        "${context.packageManager.getPackageInfo(context.packageName, 0).lastUpdateTime} $path"

    fun chosenDisc(context: Context): String? =
        PreferenceManager.getDefaultSharedPreferences(context).getString(KEY_DISC, null)

    fun setChosenDisc(context: Context, path: String) =
        PreferenceManager.getDefaultSharedPreferences(context).edit { putString(KEY_DISC, path) }

    /** This disc's game code was compared with the original's, and the player accepted it if it differs (HomeActivity.check) */
    fun codeChecked(context: Context, path: String) =
        PreferenceManager.getDefaultSharedPreferences(context).getString(KEY_CODE_CHECKED, null) == path

    fun setCodeChecked(context: Context, path: String) =
        PreferenceManager.getDefaultSharedPreferences(context).edit { putString(KEY_CODE_CHECKED, path) }
}
