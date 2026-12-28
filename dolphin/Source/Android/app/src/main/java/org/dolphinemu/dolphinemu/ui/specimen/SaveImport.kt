// SPDX-License-Identifier: GPL-2.0-or-later

package org.dolphinemu.dolphinemu.ui.specimen

import android.net.Uri
import android.util.Log
import androidx.annotation.StringRes
import androidx.appcompat.app.AlertDialog
import androidx.appcompat.app.AppCompatActivity
import androidx.lifecycle.lifecycleScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.dolphinemu.dolphinemu.NativeLibrary
import org.dolphinemu.dolphinemu.R
import org.dolphinemu.dolphinemu.features.settings.model.StringSetting
import org.dolphinemu.dolphinemu.utils.DirectoryInitialization
import org.dolphinemu.dolphinemu.utils.PrimeSave
import java.io.File
import java.io.IOException
import java.io.InputStream
import java.text.DateFormat
import java.text.ParseException
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/**
 * Prime Recomp: "Import save" of the settings page: what to choose, the question before a save is replaced, and the way back to an
 * earlier one. PrimeSave reads and writes the files. Everything here: main thread, after the directories are set up.
 */
class SaveImport(private val activity: AppCompatActivity, private val choose: () -> Unit) {
    private var reading: AlertDialog? = null

    private val folder
        get() = File(DirectoryInitialization.getUserDirectory())

    fun start() {
        if (!possible())
            return
        val earlier = PrimeSave.backups(folder)
        val dialog = AlertDialog.Builder(activity)
            .setTitle(R.string.prime_home_import_save)
            .setMessage(R.string.prime_save_intro)
            .setPositiveButton(R.string.prime_save_choose) { _, _ -> choose() }
            .setNegativeButton(R.string.cancel, null)
        if (earlier.isNotEmpty())
            dialog.setNeutralButton(R.string.prime_save_earlier) { _, _ -> showEarlier(earlier) }
        dialog.show()
    }

    /** The player chose a file */
    fun chosen(uri: Uri) = read { activity.contentResolver.openInputStream(uri) ?: throw IOException("no file") }

    /** The activity ends */
    fun close() {
        reading?.dismiss()
        reading = null
    }

    private fun showEarlier(files: List<File>) {
        AlertDialog.Builder(activity)
            .setTitle(R.string.prime_save_earlier)
            .setItems(files.map(::dateOf).toTypedArray()) { _, which -> read { files[which].inputStream() } }
            .setNegativeButton(R.string.cancel, null)
            .show()
    }

    /** When it was replaced: the date in the file's name (PrimeSave.backUp), as the player writes dates */
    private fun dateOf(file: File): String {
        val name = file.name.removePrefix("save-").removeSuffix(".bin")
        return try {
            val time = nameTime().parse(name)!!
            activity.getString(
                R.string.prime_save_replaced, DateFormat.getDateTimeInstance(DateFormat.MEDIUM, DateFormat.MEDIUM).format(time)
            )
        } catch (_: ParseException) {
            name
        }
    }

    private fun read(open: () -> InputStream) {
        if (!possible())
            return
        close()
        // (a backup of a whole user folder can have gigabytes: this may take a while)
        val job = activity.lifecycleScope.launch {
            var save: ByteArray? = null
            var current: ByteArray? = null
            var problem = 0
            withContext(Dispatchers.IO) {
                try {
                    save = open().use { PrimeSave.read(it) }
                    current = PrimeSave.current(folder)
                } catch (e: PrimeSave.SaveException) {
                    problem = describe(e.problem)
                } catch (e: Exception) { // (whatever the app that has the file throws)
                    Log.e(TAG, "cannot read the file", e)
                    problem = R.string.prime_save_read_error
                }
            }
            close()
            val found = save
            when {
                problem != 0 || found == null -> say(problem)
                current == null -> install(found)
                found.contentEquals(current) -> say(R.string.prime_save_same)
                else -> AlertDialog.Builder(activity)
                    .setTitle(R.string.prime_save_replace_title)
                    .setMessage(R.string.prime_save_replace)
                    .setPositiveButton(R.string.prime_save_replace_yes) { _, _ -> install(found) }
                    .setNegativeButton(R.string.cancel, null)
                    .show()
            }
        }
        reading = AlertDialog.Builder(activity)
            .setMessage(R.string.prime_save_reading)
            .setCancelable(false)
            .setNegativeButton(R.string.cancel) { _, _ -> job.cancel() }
            .show()
    }

    /** (written on the main thread: 112 KB, and nothing can start the game meanwhile) */
    private fun install(save: ByteArray) {
        if (!possible())
            return
        val done = try {
            val kept = PrimeSave.install(folder, save, nameTime().format(Date()))
            if (kept == null) R.string.prime_save_done else R.string.prime_save_done_kept
        } catch (e: IOException) {
            Log.e(TAG, "cannot write the save", e)
            R.string.prime_save_write_error
        }
        say(done)
    }

    /** Not while a game runs: it has the save in memory and would write over the new one. Not before the first start: PrimeSave */
    private fun possible(): Boolean {
        val problem = when {
            !NativeLibrary.IsUninitialized() -> R.string.prime_save_running
            StringSetting.MAIN_FS_PATH.string.isNotEmpty() -> R.string.prime_save_other_folder
            !PrimeSave.gameHasStarted(folder) -> R.string.prime_save_start_first
            else -> return true
        }
        say(problem)
        return false
    }

    private fun say(@StringRes message: Int) {
        AlertDialog.Builder(activity)
            .setTitle(R.string.prime_home_import_save)
            .setMessage(message)
            .setPositiveButton(R.string.ok, null)
            .show()
    }

    companion object {
        private const val TAG = "SaveImport"

        /** For the names of kept saves: sorted by name they are sorted by time */
        fun nameTime() = SimpleDateFormat("yyyy-MM-dd_HHmmss", Locale.ROOT)

        private fun describe(problem: PrimeSave.Problem) = when (problem) {
            PrimeSave.Problem.NOT_A_SAVE -> R.string.prime_save_not_a_save
            PrimeSave.Problem.OTHER_GAME -> R.string.prime_save_other_game
            PrimeSave.Problem.DAMAGED -> R.string.prime_save_damaged
            PrimeSave.Problem.NONE_IN_ZIP -> R.string.prime_save_none_in_zip
        }
    }
}
