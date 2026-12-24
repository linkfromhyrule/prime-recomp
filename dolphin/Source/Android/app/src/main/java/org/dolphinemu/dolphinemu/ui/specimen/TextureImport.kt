// SPDX-License-Identifier: GPL-2.0-or-later

package org.dolphinemu.dolphinemu.ui.specimen

import android.content.Context
import android.net.Uri
import android.os.Handler
import android.os.Looper
import android.os.ParcelFileDescriptor
import android.provider.OpenableColumns
import android.util.Log
import androidx.lifecycle.LiveData
import androidx.lifecycle.MutableLiveData
import org.dolphinemu.dolphinemu.NativeLibrary
import org.dolphinemu.dolphinemu.R
import org.dolphinemu.dolphinemu.features.primemap.PromptSync
import kotlin.concurrent.thread

/**
 * Prime Recomp: installs texture packs from the archives the player chose (TexturePacks.h does the work). Belongs to the process, not
 * to a screen: it goes on while the player is in another app (PreparationService).
 */
object TextureImport {
    /** As PackResult in TexturePacks.h */
    private enum class Result {
        OK, CANCELLED, NOT_AN_ARCHIVE, INCOMPLETE, DAMAGED, UNSUPPORTED, NO_TEXTURES, NO_STORAGE, READ_ERROR, WRITE_ERROR
    }

    class Status(
        /** The archive being installed, and which of how many it is */
        val name: String, val number: Int, val count: Int,
        /** null: still at it. What to tell the player */
        val message: String? = null,
        /** At least one pack was installed */
        val installed: Boolean = false
    )

    private const val TAG = "TextureImport"
    private val PART = Regex("""(.+)\.(\d{3})""")
    private val mutableStatus = MutableLiveData<Status?>(null)

    /** null: nothing to show */
    val status: LiveData<Status?> = mutableStatus

    /** The work goes on */
    @Volatile
    var busy = false
        private set

    @Volatile
    private var cancelled = false

    /** 0 to 1; below 0: not known yet */
    val progress: Float
        get() = NativeLibrary.GetPrimeRecompTextureProgress().let { if (it[1] <= 0) -1f else it[0].toFloat() / it[1] }

    fun cancel() {
        cancelled = true
        NativeLibrary.CancelPrimeRecompTextures(true)
    }

    /** Main thread: the player has read the result */
    fun seen() {
        if (!busy)
            mutableStatus.value = null
    }

    /** A pack: an archive, or the parts of one */
    private class Pack(val name: String, val parts: List<Pair<Int, Uri>>) {
        /** Its open files; null: one of them cannot be opened */
        var files: List<ParcelFileDescriptor>? = null

        fun close() {
            files?.forEach { it.close() }
            files = null
        }
    }

    /** Main thread, while the app is in front */
    fun start(context: Context, uris: List<Uri>) {
        if (busy || uris.isEmpty())
            return
        val app = context.applicationContext
        busy = true
        cancelled = false
        NativeLibrary.CancelPrimeRecompTextures(false)
        mutableStatus.value = Status("", 1, 1)
        PreparationService.start(app)
        thread(name = "PrimeRecompTextures") {
            var last = Status("", 1, 1)
            var installed = false
            val lines = ArrayList<String>()
            var packs = emptyList<Pack>()
            try {
                packs = group(uris.map { nameOf(app, it) to it })
                // All at once, at the beginning: the picker's permission to read them ends with the activity, the import does not
                for (pack in packs) {
                    if (!cancelled)
                        open(app, pack)
                }
                for ((i, pack) in packs.withIndex()) {
                    last = Status(pack.name, i + 1, packs.size)
                    mutableStatus.postValue(last)
                    val result = if (cancelled) Result.CANCELLED else install(pack)
                    pack.close()
                    installed = installed || result == Result.OK
                    lines += describe(app, pack.name, result)
                    if (result == Result.CANCELLED)
                        break
                }
            } catch (e: Exception) {
                Log.w(TAG, "texture import failed", e)
                lines += describe(app, last.name, Result.READ_ERROR)
            } finally {
                packs.forEach { it.close() }
            }
            if (installed)
                PromptSync.packsChanged()
            busy = false
            mutableStatus.postValue(Status(last.name, last.number, last.count, lines.joinToString("\n\n"), installed))
            Handler(Looper.getMainLooper()).post { PreparationService.workDone() }
        }
    }

    /** Parts of one archive (name.7z.001, .002, ...) belong together, whatever order the picker gives them in */
    private fun group(files: List<Pair<String, Uri>>): List<Pack> {
        val packs = LinkedHashMap<String, Pack>()
        for ((name, uri) in files.sortedBy { it.first.lowercase() }) {
            val part = PART.matchEntire(name)
            val whole = part?.groupValues?.get(1) ?: name
            val number = part?.groupValues?.get(2)?.toInt() ?: 1
            val before = packs[whole.lowercase()]?.parts.orEmpty()
            packs[whole.lowercase()] = Pack(whole, (before + (number to uri)).sortedBy { it.first })
        }
        return packs.values.toList()
    }

    private fun open(context: Context, pack: Pack) {
        val files = ArrayList<ParcelFileDescriptor>()
        try {
            // A copy of the descriptor: the resolver's own one ties this app to the process that gives the file while it is open, and
            // Android ends both when that process fails. The Downloads provider's process also runs USB file transfer, which can
            // fail on the thousands of new files of a pack (seen on the Thor, 2026-12-24).
            for ((_, uri) in pack.parts)
                files += context.contentResolver.openFileDescriptor(uri, "r")?.use { it.dup() } ?: throw java.io.IOException("no file")
            pack.files = files
        } catch (e: Exception) { // (the file is gone, or its app does not give it)
            Log.w(TAG, "${pack.name}: $e")
            files.forEach { it.close() }
        }
    }

    private fun install(pack: Pack): Result {
        if (pack.parts.map { it.first } != (1..pack.parts.size).toList())
            return Result.INCOMPLETE // (a missing last part shows when it is read)
        val files = pack.files ?: return Result.READ_ERROR
        return Result.entries[NativeLibrary.InstallPrimeRecompTextures(files.map { it.fd }.toIntArray(), pack.name)]
    }

    private fun describe(context: Context, name: String, result: Result): String {
        val numbers = NativeLibrary.GetPrimeRecompTextureProgress()
        return when (result) {
            Result.OK -> context.resources.getQuantityString(R.plurals.prime_textures_ok, numbers[2].toInt(), name, numbers[2].toInt())
            Result.CANCELLED -> context.getString(R.string.prime_textures_cancelled, name)
            Result.NOT_AN_ARCHIVE -> context.getString(R.string.prime_textures_not_an_archive, name)
            Result.INCOMPLETE -> context.getString(R.string.prime_textures_incomplete, name)
            Result.DAMAGED -> context.getString(R.string.prime_textures_damaged, name)
            Result.UNSUPPORTED -> context.getString(R.string.prime_textures_unsupported, name)
            Result.NO_TEXTURES -> context.getString(R.string.prime_textures_none, name)
            Result.NO_STORAGE ->
                if (numbers[3] > 0) context.getString(R.string.prime_textures_storage_short, name, (numbers[3] shr 20).toInt() + 1)
                else context.getString(R.string.prime_textures_no_storage, name)
            Result.READ_ERROR -> context.getString(R.string.prime_textures_read_error, name)
            Result.WRITE_ERROR -> context.getString(R.string.prime_textures_write_error, name)
        }
    }

    private fun nameOf(context: Context, uri: Uri): String {
        val name = try {
            context.contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)
                ?.use { if (it.moveToFirst()) it.getString(0) else null }
        } catch (_: Exception) {
            null
        }
        return name ?: uri.lastPathSegment?.substringAfterLast('/') ?: "?"
    }
}
