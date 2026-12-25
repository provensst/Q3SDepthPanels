package com.questdepth.panels

import android.annotation.SuppressLint
import android.content.pm.PackageManager
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.SurfaceTexture
import android.os.Bundle
import android.os.SystemClock
import android.view.MotionEvent
import android.view.Surface
import android.view.View
import android.webkit.WebChromeClient
import android.webkit.WebSettings
import android.webkit.WebView
import android.webkit.WebViewClient
import android.widget.FrameLayout
import android.widget.Toast
import androidx.appcompat.app.AppCompatActivity
import androidx.core.app.ActivityCompat
import androidx.core.content.ContextCompat
import java.util.concurrent.ConcurrentHashMap

class MainActivity : AppCompatActivity() {

    companion object {
        private const val REQ_SCENE_PERMISSION = 1001
        private const val PERMISSION_USE_SCENE = "com.oculus.permission.USE_SCENE"

        init {
            System.loadLibrary("openxr_loader")
            System.loadLibrary("questdepthpanels")
        }
    }

    private data class WebPanel(
        val id: Int,
        val width: Int,
        val height: Int,
        val surfaceTexture: SurfaceTexture,
        val surface: Surface,
        val webView: WebView,
        var downTime: Long = 0L
    )

    private lateinit var hiddenContainer: FrameLayout
    private val panels = ConcurrentHashMap<Int, WebPanel>()

    private external fun nativeInit()
    private external fun nativeOnScenePermissionResult(granted: Boolean)
    private external fun nativeDestroy()

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)

        hiddenContainer = FrameLayout(this)
        setContentView(hiddenContainer)

        nativeInit()
        checkAndRequestScenePermission()
    }

    private fun checkAndRequestScenePermission() {
        val granted = ContextCompat.checkSelfPermission(this, PERMISSION_USE_SCENE) ==
            PackageManager.PERMISSION_GRANTED
        if (granted) {
            nativeOnScenePermissionResult(true)
        } else {
            ActivityCompat.requestPermissions(
                this,
                arrayOf(PERMISSION_USE_SCENE),
                REQ_SCENE_PERMISSION
            )
        }
    }

    override fun onRequestPermissionsResult(
        requestCode: Int,
        permissions: Array<out String>,
        grantResults: IntArray
    ) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults)
        if (requestCode == REQ_SCENE_PERMISSION) {
            val granted = grantResults.isNotEmpty() &&
                grantResults[0] == PackageManager.PERMISSION_GRANTED
            nativeOnScenePermissionResult(granted)
            if (!granted) {
                showToast("Spatial Data permission denied — Depth occlusion disabled")
            }
        }
    }

    @SuppressLint("SetJavaScriptEnabled")
    @Suppress("unused")
    fun createWebPanel(panelId: Int, textureId: Int, width: Int, height: Int, url: String) {
        val surfaceTexture = SurfaceTexture(textureId).apply {
            setDefaultBufferSize(width, height)
        }
        val surface = Surface(surfaceTexture)

        runOnUiThread {
            val webView = object : WebView(this) {
                override fun onDraw(canvas: Canvas) {
                    val lockedCanvas = try {
                        surface.lockCanvas(null)
                    } catch (_: Exception) {
                        null
                    }
                    if (lockedCanvas != null) {
                        lockedCanvas.drawColor(Color.WHITE)
                        val scaleX = lockedCanvas.width.toFloat() / width.coerceAtLeast(1)
                        val scaleY = lockedCanvas.height.toFloat() / height.coerceAtLeast(1)
                        lockedCanvas.scale(scaleX, scaleY)
                        super.onDraw(lockedCanvas)
                        try {
                            surface.unlockCanvasAndPost(lockedCanvas)
                        } catch (_: Exception) {
                        }
                    } else {
                        super.onDraw(canvas)
                    }
                }
            }

            webView.settings.apply {
                javaScriptEnabled = true
                domStorageEnabled = true
                mediaPlaybackRequiresUserGesture = false
                loadWithOverviewMode = true
                useWideViewPort = true
                mixedContentMode = WebSettings.MIXED_CONTENT_COMPATIBILITY_MODE
                userAgentString =
                    "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/126.0.0.0 Safari/537.36"
            }
            webView.webViewClient = WebViewClient()
            webView.webChromeClient = WebChromeClient()
            webView.layoutParams = FrameLayout.LayoutParams(width, height)

            val specW = View.MeasureSpec.makeMeasureSpec(width, View.MeasureSpec.EXACTLY)
            val specH = View.MeasureSpec.makeMeasureSpec(height, View.MeasureSpec.EXACTLY)
            webView.measure(specW, specH)
            webView.layout(0, 0, width, height)
            webView.setLayerType(View.LAYER_TYPE_SOFTWARE, null)

            hiddenContainer.addView(webView)
            webView.loadUrl(url)

            panels[panelId] = WebPanel(panelId, width, height, surfaceTexture, surface, webView)
        }
    }

    @Suppress("unused")
    fun updateWebPanelTexture(panelId: Int) {
        val panel = panels[panelId] ?: return
        try {
            panel.surfaceTexture.updateTexImage()
        } catch (_: Exception) {
        }
        runOnUiThread {
            panel.webView.invalidate()
        }
    }

    @Suppress("unused")
    fun sendTouchToPanel(panelId: Int, action: Int, x: Float, y: Float) {
        val panel = panels[panelId] ?: return
        val now = SystemClock.uptimeMillis()
        if (action == MotionEvent.ACTION_DOWN) {
            panel.downTime = now
        }
        runOnUiThread {
            val ev = MotionEvent.obtain(panel.downTime, now, action, x, y, 0)
            panel.webView.dispatchTouchEvent(ev)
            ev.recycle()
        }
    }

    @Suppress("unused")
    fun showToast(message: String) {
        runOnUiThread {
            Toast.makeText(this, message, Toast.LENGTH_SHORT).show()
        }
    }

    override fun onDestroy() {
        nativeDestroy()
        panels.values.forEach { panel ->
            panel.webView.destroy()
            panel.surface.release()
            panel.surfaceTexture.release()
        }
        panels.clear()
        super.onDestroy()
    }
}
