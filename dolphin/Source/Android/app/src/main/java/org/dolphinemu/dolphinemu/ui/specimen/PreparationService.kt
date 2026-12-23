// SPDX-License-Identifier: GPL-2.0-or-later

package org.dolphinemu.dolphinemu.ui.specimen

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.os.Build
import android.os.IBinder
import android.util.Log
import androidx.core.app.NotificationCompat
import androidx.core.app.ServiceCompat
import org.dolphinemu.dolphinemu.R

/**
 * Prime Recomp: keeps the process going while GamePreparation (the first compile takes ~20 min) or TextureImport works when the player leaves the
 * app: a foreground service. It does no work itself. No wake lock: the work pauses while the screen is off (GamePreparation). The app does not ask for
 * the notification permission (user, 2026-12-10), so its notification shows only where Android lists running apps.
 */
class PreparationService : Service() {
    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        try {
            ServiceCompat.startForeground(
                this, NOTIFICATION, notification(),
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC else 0
            )
        } catch (e: Exception) {
            // (Android 12+ refuses it from the background: it is only asked for while the app is in front, and Android 15's 6 h
            // data-sync limit starts again each time the app comes to the front. Should it happen anyway, the work goes on.)
            Log.w(TAG, "no foreground service: $e")
            stopSelf()
            return START_NOT_STICKY
        }
        if (!GamePreparation.busy && !TextureImport.busy) { // (done meanwhile: Android wants startForeground in any case once asked)
            stop()
            return START_NOT_STICKY
        }
        GamePreparation.service = this // (workDone comes at the end; both on the main thread)
        return START_NOT_STICKY // (should the process die, the next start of the app goes on with the work)
    }

    override fun onTimeout(startId: Int, fgsType: Int) = stop() // (Android 15: the data-sync limit)

    override fun onDestroy() {
        if (GamePreparation.service === this)
            GamePreparation.service = null
        super.onDestroy()
    }

    private fun stop() {
        if (GamePreparation.service === this)
            GamePreparation.service = null
        ServiceCompat.stopForeground(this, ServiceCompat.STOP_FOREGROUND_REMOVE)
        stopSelf()
    }

    private fun notification(): Notification {
        val manager = getSystemService(NOTIFICATION_SERVICE) as NotificationManager
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O && manager.getNotificationChannel(CHANNEL) == null) {
            manager.createNotificationChannel(
                NotificationChannel(CHANNEL, getString(R.string.prime_prepare_channel), NotificationManager.IMPORTANCE_LOW)
            )
        }
        val open = packageManager.getLaunchIntentForPackage(packageName)?.let {
            PendingIntent.getActivity(this, 0, it, PendingIntent.FLAG_IMMUTABLE)
        }
        return NotificationCompat.Builder(this, CHANNEL)
            .setSmallIcon(R.drawable.ic_dolphin_silhouette)
            .setContentTitle(getString(R.string.prime_prepare_notification))
            .setOngoing(true)
            .setSilent(true)
            .setContentIntent(open)
            .build()
    }

    companion object {
        private const val TAG = "PrimeRecomp"
        private const val CHANNEL = "prime_recomp_prepare"
        private const val NOTIFICATION = 7001

        /** Main thread: GamePreparation's or TextureImport's work is over */
        fun workDone() {
            if (!GamePreparation.busy && !TextureImport.busy)
                GamePreparation.service?.stop()
        }

        /** While the app is in front (Android 12+ does not start one from the background); GamePreparation.keepRunning */
        fun start(context: Context) {
            try {
                context.startForegroundService(Intent(context, PreparationService::class.java))
            } catch (e: Exception) {
                Log.w(TAG, "preparation service not started: $e")
            }
        }

    }
}
