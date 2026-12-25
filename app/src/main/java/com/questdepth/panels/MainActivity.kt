package com.questdepth.panels

import android.annotation.SuppressLint
import android.content.pm.PackageManager
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.RectF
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

    private data class SettingsButton(
        val id: Int,
        val label: String,
        val rect: RectF
    )

    private lateinit var hiddenContainer: FrameLayout
    private val panels = ConcurrentHashMap<Int, WebPanel>()

    private var settingsTex: SurfaceTexture? = null
    private var settingsSurface: Surface? = null
    private val settingsW = 1024
    private val settingsH = 660

    private var statusPerm = "WAIT"
    private var statusDepth = "INIT"
    private var statusFrames = "NO"
    private var currentMode = 2 // 0=Off, 1=Hard, 2=Soft, 3=Debug
    private var currentBias = 0.035f
    private var currentHaloTrim = 0.018f
    private var isPlankGame = false
    private var fallAltitude = 120.0f

    private val settingsButtons = listOf(
        // Row 1: Occlusion mode
        SettingsButton(1, "SOFT",  RectF(40f, 165f, 265f, 240f)),
        SettingsButton(2, "HARD",  RectF(285f, 165f, 505f, 240f)),
        SettingsButton(3, "OFF",   RectF(525f, 165f, 745f, 240f)),
        SettingsButton(4, "DEBUG", RectF(765f, 165f, 984f, 240f)),
        // Row 2: Halo trim (anti-outline!)
        SettingsButton(10, "- ОРЕОЛ", RectF(40f, 270f, 320f, 345f)),
        SettingsButton(11, "+ ОРЕОЛ", RectF(704f, 270f, 984f, 345f)),
        // Row 3: Depth bias
        SettingsButton(5, "- BIAS", RectF(40f, 370f, 320f, 445f)),
        SettingsButton(6, "+ BIAS", RectF(704f, 370f, 984f, 445f)),
        // Row 4: Mode switch & actions
        SettingsButton(12, "ИГРА: ДОЩЕЧКА", RectF(40f, 480f, 490f, 565f)),
        SettingsButton(13, "Сброс / Старт",  RectF(515f, 480f, 750f, 565f)),
        SettingsButton(7,  "+ YouTube",      RectF(770f, 480f, 984f, 565f)),
        // Row 5: Permission retry
        SettingsButton(9, "Повторить запрос USE_SCENE", RectF(40f, 580f, 984f, 635f))
    )

    private external fun nativeInit()
    private external fun nativeOnScenePermissionResult(granted: Boolean)
    private external fun nativeDestroy()
    private external fun nativeSettingsAction(actionId: Int)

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
            statusPerm = "OK"
            nativeOnScenePermissionResult(true)
        } else {
            statusPerm = "ASKING"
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
            statusPerm = if (granted) "OK" else "DENIED"
            nativeOnScenePermissionResult(granted)
        }
    }

    @Suppress("unused")
    fun createSettingsPanel(textureId: Int) {
        settingsTex = SurfaceTexture(textureId).apply {
            setDefaultBufferSize(settingsW, settingsH)
        }
        settingsSurface = Surface(settingsTex)
        drawSettingsCanvas()
    }

    @Suppress("unused")
    fun updateSettingsState(
        mode: Int,
        bias: Float,
        haloTrim: Float,
        plankActive: Boolean,
        altitude: Float,
        depthStatus: String,
        framesOk: Boolean
    ) {
        currentMode = mode
        currentBias = bias
        currentHaloTrim = haloTrim
        isPlankGame = plankActive
        fallAltitude = altitude
        statusDepth = depthStatus
        statusFrames = if (framesOk) "OK" else "NONE"
        drawSettingsCanvas()
    }

    @Suppress("unused")
    fun updateSettingsTexture() {
        try {
            settingsTex?.updateTexImage()
        } catch (_: Exception) {
        }
    }

    @Suppress("unused")
    fun handleSettingsClick(nx: Float, ny: Float) {
        val px = nx * settingsW
        val py = ny * settingsH
        for (btn in settingsButtons) {
            if (btn.rect.contains(px, py)) {
                if (btn.id == 9) {
                    runOnUiThread { checkAndRequestScenePermission() }
                } else {
                    nativeSettingsAction(btn.id)
                }
                break
            }
        }
    }

    private fun drawSettingsCanvas() {
        val s = settingsSurface ?: return
        val canvas = try {
            s.lockCanvas(null)
        } catch (_: Exception) {
            null
        } ?: return

        try {
            val bgPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
                color = Color.parseColor("#0F1522")
            }
            canvas.drawRoundRect(0f, 0f, settingsW.toFloat(), settingsH.toFloat(), 28f, 28f, bgPaint)

            val borderPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
                style = Paint.Style.STROKE
                strokeWidth = 5f
                color = if (isPlankGame) Color.parseColor("#F59E0B") else Color.parseColor("#3B82F6")
            }
            canvas.drawRoundRect(3f, 3f, settingsW - 3f, settingsH - 3f, 28f, 28f, borderPaint)

            val titlePaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
                color = Color.WHITE
                textSize = 38f
                isFakeBoldText = true
            }
            val title = if (isPlankGame)
                String.format("ДОЩЕЧКА 120м — Высота: %.1f м", fallAltitude)
            else
                "Quest Depth Panels v4 — Настройки"
            canvas.drawText(title, 40f, 58f, titlePaint)

            val infoPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
                textSize = 26f
                color = if (statusFrames == "OK") Color.parseColor("#4ADE80")
                        else Color.parseColor("#F87171")
            }
            canvas.drawText(
                "USE_SCENE: $statusPerm   |   Depth: $statusDepth   |   Кадры: $statusFrames",
                40f, 106f, infoPaint
            )

            val labelPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
                color = Color.parseColor("#94A3B8")
                textSize = 22f
            }
            canvas.drawText("Режим окклюзии (пальцы / тело в игре):", 40f, 148f, labelPaint)

            val btnPaint = Paint(Paint.ANTI_ALIAS_FLAG)
            val btnText = Paint(Paint.ANTI_ALIAS_FLAG).apply {
                color = Color.WHITE
                textSize = 28f
                textAlign = Paint.Align.CENTER
                isFakeBoldText = true
            }

            for (btn in settingsButtons) {
                val label = if (btn.id == 12 && isPlankGame) "◀ НАЗАД К ОКНАМ" else btn.label
                val active = (btn.id == 1 && currentMode == 2) ||
                             (btn.id == 2 && currentMode == 1) ||
                             (btn.id == 3 && currentMode == 0) ||
                             (btn.id == 4 && currentMode == 3)
                btnPaint.color = when {
                    active -> Color.parseColor("#2563EB")
                    btn.id == 12 && isPlankGame -> Color.parseColor("#0EA5E9")
                    btn.id == 12 -> Color.parseColor("#D97706")
                    btn.id == 13 -> Color.parseColor("#16A34A")
                    btn.id == 9 -> Color.parseColor("#475569")
                    else -> Color.parseColor("#1E293B")
                }
                canvas.drawRoundRect(btn.rect, 14f, 14f, btnPaint)
                val cy = btn.rect.centerY() - (btnText.descent() + btnText.ascent()) / 2f
                canvas.drawText(label, btn.rect.centerX(), cy, btnText)
            }

            val valText = Paint(Paint.ANTI_ALIAS_FLAG).apply {
                color = Color.WHITE
                textSize = 30f
                textAlign = Paint.Align.CENTER
                isFakeBoldText = true
            }
            canvas.drawText(
                String.format("Обрезка ореола: %.1f см", currentHaloTrim * 100f),
                settingsW / 2f, 318f, valText
            )
            canvas.drawText(
                String.format("Bias: %.1f см", currentBias * 100f),
                settingsW / 2f, 418f, valText
            )
        } finally {
            try {
                s.unlockCanvasAndPost(canvas)
            } catch (_: Exception) {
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
    }

    override fun onDestroy() {
        nativeDestroy()
        panels.values.forEach { panel ->
            panel.webView.destroy()
            panel.surface.release()
            panel.surfaceTexture.release()
        }
        panels.clear()
        settingsSurface?.release()
        settingsTex?.release()
        super.onDestroy()
    }
}
