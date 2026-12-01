package com.btgw.host

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.net.wifi.WifiManager
import android.os.Build
import android.os.IBinder
import android.util.Log
import com.chaquo.python.Python
import com.chaquo.python.android.AndroidPlatform
import java.util.concurrent.atomic.AtomicBoolean

/**
 * Foreground service that runs the Python host on 127.0.0.1:8080.
 * The WebView loads that address. Boards are reached over Wi-Fi.
 */
class ServerService : Service() {
    companion object {
        const val PORT = 8080
        private const val CHANNEL = "btgw_host"
        private const val TAG = "btgw-svc"
        val ready = AtomicBoolean(false)
        @Volatile var failure: String? = null
        private val starting = AtomicBoolean(false)
    }

    private var multicast: WifiManager.MulticastLock? = null

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        try {
            startForegroundNotification()
        } catch (e: Exception) {
            // Android 14+ can reject a foreground start in some states.
            // Don't crash the process; the WebView is still the UI.
            Log.w(TAG, "startForeground failed (continuing without promotion): $e")
        }
        if (starting.compareAndSet(false, true) && !ready.get()) {
            Thread({ runHost() }, "btgw-host").apply { isDaemon = false }.start()
        }
        return START_STICKY
    }

    private fun runHost() {
        try {
            try {
                holdMulticast()
            } catch (e: Exception) {
                Log.w(TAG, "multicast lock not acquired: $e")
            }
            val roots = WebAssets.prepare(applicationContext)
            if (!Python.isStarted()) {
                Python.start(AndroidPlatform(applicationContext))
            }
            Log.i(TAG, "serving ${roots.web} on 127.0.0.1:$PORT")
            ready.set(true)
            Python.getInstance().getModule("host.embed").callAttr(
                "serve",
                roots.web.absolutePath,
                PORT,
                roots.apps?.absolutePath ?: "",
                roots.imports.absolutePath,
            )
        } catch (e: Exception) {
            ready.set(false)
            failure = e.message ?: e.javaClass.simpleName
            Log.e(TAG, "host failed to start", e)
        }
    }

    private fun holdMulticast() {
        val wifi = applicationContext.getSystemService(Context.WIFI_SERVICE) as? WifiManager
            ?: return
        val lock = wifi.createMulticastLock("btgw-mdns")
        lock.setReferenceCounted(false)
        lock.acquire()
        multicast = lock
    }

    private fun startForegroundNotification() {
        val nm = getSystemService(NotificationManager::class.java)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            nm.createNotificationChannel(
                NotificationChannel(CHANNEL, "BTGW", NotificationManager.IMPORTANCE_LOW)
            )
        }
        val notif: Notification = Notification.Builder(this, CHANNEL)
            .setContentTitle("BTGW")
            .setContentText("Web UI at http://127.0.0.1:$PORT/")
            .setSmallIcon(android.R.drawable.stat_sys_data_bluetooth)
            .setOngoing(true)
            .build()
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            startForeground(1, notif, ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC)
        } else {
            startForeground(1, notif)
        }
    }
}
