package com.btgw.host

import android.Manifest
import android.content.Intent
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.util.Log
import android.webkit.ValueCallback
import android.webkit.WebChromeClient
import android.webkit.WebView
import android.webkit.WebViewClient
import androidx.activity.ComponentActivity
import androidx.activity.result.ActivityResult
import androidx.activity.result.ActivityResultLauncher
import androidx.activity.result.contract.ActivityResultContracts

/**
 * Starts [ServerService] and shows the web UI in a WebView at the loopback
 * host. Boards are reached over Wi-Fi by that host, not over USB.
 */
class MainActivity : ComponentActivity() {
    companion object {
        private const val TAG = "btgw-act"
    }

    private lateinit var web: WebView
    private var loadRetries = 0

    // WebView <input type=file> does not open a picker unless
    // onShowFileChooser launches one and returns the Uri.
    private var filePathCallback: ValueCallback<Array<Uri>>? = null
    private val filePicker: ActivityResultLauncher<Intent> =
        registerForActivityResult(ActivityResultContracts.StartActivityForResult()) { res: ActivityResult ->
            val cb = filePathCallback
            filePathCallback = null
            if (cb == null) return@registerForActivityResult
            val uri = res.data?.data
            cb.onReceiveValue(if (res.resultCode == RESULT_OK && uri != null) arrayOf(uri) else arrayOf())
        }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        if (Build.VERSION.SDK_INT >= 33) {
            requestPermissions(arrayOf(Manifest.permission.POST_NOTIFICATIONS), 1)
        }

        web = WebView(this)
        web.settings.javaScriptEnabled = true
        web.settings.domStorageEnabled = true
        web.settings.allowFileAccess = true
        web.settings.allowContentAccess = true
        web.webChromeClient = object : WebChromeClient() {
            override fun onShowFileChooser(
                webView: WebView?,
                callback: ValueCallback<Array<Uri>>?,
                params: FileChooserParams?
            ): Boolean {
                filePathCallback?.onReceiveValue(null)
                filePathCallback = callback
                val intent = (params?.createIntent() ?: Intent(Intent.ACTION_GET_CONTENT)).apply {
                    addCategory(Intent.CATEGORY_OPENABLE)
                    // accept=".ext" is a file extension, not a MIME type. A picker
                    // cannot resolve that type, so offer every file.
                    type = "*/*"
                }
                return try {
                    filePicker.launch(intent); true
                } catch (e: Exception) {
                    Log.w(TAG, "file chooser launch failed: $e"); filePathCallback = null; false
                }
            }
        }
        web.webViewClient = object : WebViewClient() {
            override fun onReceivedError(
                v: WebView,
                req: android.webkit.WebResourceRequest?,
                err: android.webkit.WebResourceError?
            ) {
                if (req != null && !req.isForMainFrame) return
                if (loadRetries++ < 40) {
                    v.postDelayed({ v.loadUrl("http://127.0.0.1:${ServerService.PORT}/") }, 500)
                } else {
                    val why = ServerService.failure ?: "the page did not load"
                    v.loadData(
                        "<p>BTGW host did not come up. $why</p>",
                        "text/html", "utf-8"
                    )
                }
            }
        }
        setContentView(web)
        web.loadData("<p>Starting BTGW host…</p>", "text/html", "utf-8")
        startServer()
        waitThenLoad()
    }

    private fun waitThenLoad() {
        web.postDelayed({
            val failed = ServerService.failure
            when {
                ServerService.ready.get() ->
                    web.loadUrl("http://127.0.0.1:${ServerService.PORT}/")
                failed != null ->
                    web.loadData("<p>BTGW host did not come up. $failed</p>", "text/html", "utf-8")
                else -> waitThenLoad()
            }
        }, 300)
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        startServer()
    }

    private fun startServer() {
        val svc = Intent(this, ServerService::class.java)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) startForegroundService(svc)
        else startService(svc)
    }
}
