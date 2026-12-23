// SPDX-License-Identifier: GPL-2.0-or-later

package org.dolphinemu.dolphinemu.activities

import android.view.View
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.lifecycleScope
import androidx.lifecycle.repeatOnLifecycle
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import org.dolphinemu.dolphinemu.NativeLibrary
import org.dolphinemu.dolphinemu.R
import org.dolphinemu.dolphinemu.databinding.PrimeRecompProgressBinding

/**
 * Prime Recomp: what the game screen shows while a game's translated code is loaded (seconds) or compiled (minutes, the
 * first time, for all games in one go). The game stands still then and draws nothing.
 */
class PrimeRecompProgress(
    private val activity: EmulationActivity, private val binding: PrimeRecompProgressBinding
) {
    fun start() {
        activity.lifecycleScope.launch {
            activity.repeatOnLifecycle(Lifecycle.State.STARTED) {
                while (true) {
                    update(NativeLibrary.GetPrimeRecompProgress())
                    delay(INTERVAL_MS)
                }
            }
        }
    }

    private fun update(progress: IntArray) {
        val (game, done, total, secondsLeft, all) = progress
        val name = GAMES.getOrNull(game)
        if (name == null) {
            binding.root.visibility = View.GONE
            return
        }

        // The total is only known for a real compile; code that is compiled already loads in seconds
        val compiling = total > 0
        val preparingAll = all != 0
        binding.progressTitle.text = when {
            preparingAll && compiling -> activity.getString(R.string.prime_recomp_preparing_all)
            preparingAll -> activity.getString(R.string.prime_recomp_checking_all)
            compiling -> activity.getString(R.string.prime_recomp_preparing, activity.getString(name))
            else -> activity.getString(R.string.prime_recomp_loading, activity.getString(name))
        }
        binding.progressGame.visibility = if (preparingAll && compiling) View.VISIBLE else View.GONE
        binding.progressGame.text = activity.getString(R.string.prime_recomp_current, activity.getString(name))
        binding.progressHint.setText(
            if (preparingAll) R.string.prime_recomp_hint_all else R.string.prime_recomp_hint
        )
        val textVisibility = if (compiling) View.VISIBLE else View.INVISIBLE
        binding.progressStatus.visibility = textVisibility
        binding.progressHint.visibility = textVisibility
        if (compiling) {
            val percent = (done * 100 / total).coerceIn(0, 99)
            binding.progressBar.setProgressCompat(percent, true)
            binding.progressStatus.text = when {
                secondsLeft < 0 -> activity.getString(R.string.prime_recomp_percent, percent)
                secondsLeft < 60 -> activity.getString(R.string.prime_recomp_percent_soon, percent)
                else -> {
                    val minutes = (secondsLeft + 30) / 60
                    activity.resources.getQuantityString(
                        R.plurals.prime_recomp_percent_minutes, minutes, percent, minutes
                    )
                }
            }
        } else if (!binding.progressBar.isIndeterminate) {
            // (the bar can only change to indeterminate while it is hidden)
            binding.progressBar.visibility = View.INVISIBLE
            binding.progressBar.isIndeterminate = true
            binding.progressBar.visibility = View.VISIBLE
        }
        binding.root.visibility = View.VISIBLE
    }

    companion object {
        private const val INTERVAL_MS = 250L

        /** By LoadProgress.game (AotCore.h) */
        private val GAMES = listOf(
            R.string.prime_recomp_game_menu,
            R.string.prime_recomp_game_1,
            R.string.prime_recomp_game_2,
            R.string.prime_recomp_game_3
        )
    }
}
