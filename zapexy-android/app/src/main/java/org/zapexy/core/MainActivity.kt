package org.zapexy.core

import android.annotation.SuppressLint
import android.content.res.Configuration
import android.os.Build
import android.os.Bundle
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.view.WindowManager
import android.widget.FrameLayout
import android.widget.ScrollView
import android.widget.TextView
import androidx.appcompat.app.AlertDialog
import androidx.appcompat.app.AppCompatActivity
import androidx.core.content.ContextCompat
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.zapexy.core.databinding.ActivityMainBinding
import org.zapexy.core.diagnostics.DisplayModeInfo
import org.zapexy.core.diagnostics.DisplayModeManager
import org.zapexy.core.diagnostics.HardwareReportExporter
import org.zapexy.core.diagnostics.RootProbeResult
import org.zapexy.core.nativebridge.GraphicsBackend
import org.zapexy.core.nativebridge.NativeDisplayEngine
import org.zapexy.core.nativebridge.PresentMode
import java.util.Locale
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt

class MainActivity : AppCompatActivity() {

    private lateinit var binding: ActivityMainBinding
    private lateinit var nativeEngine: NativeDisplayEngine
    private lateinit var displayModeManager: DisplayModeManager
    private lateinit var kdeBridge: org.zapexy.core.desktop.KdeDesktopBridge

    private val uiScope = CoroutineScope(Dispatchers.Main + SupervisorJob())
    private var hudLoopJob: Job? = null
    private var sweepJob: Job? = null
    private var kdeSessionJob: Job? = null

    private var currentBackend = GraphicsBackend.VULKAN
    private var currentPresentMode = PresentMode.FIFO
    private var supportedModes: List<DisplayModeInfo> = emptyList()
    private var selectedModeIndex = 0
    private var isFullscreenMode = true
    private var isHudVisible = true
    private var isWaylandMode = false
    private var isDemoClientOn = false
    private var isKdeRunning = false

    private enum class WorkloadPreset(val windows: Int, val octaves: Float, val label: String) {
        DESKTOP(10, 6f, "Desktop (10)"),
        HEAVY(48, 10f, "Heavy (48)"),
        STRESS(96, 14f, "Stress (96)")
    }

    private var workloadIndex = 0
    private var lastRootProbe = RootProbeResult()
    private var lastSweepLog = ""
    private var currentSurfaceW = 0
    private var currentSurfaceH = 0

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)

        WindowCompat.setDecorFitsSystemWindows(window, false)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            window.attributes = window.attributes.apply {
                layoutInDisplayCutoutMode =
                    WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
            }
        }
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)

        binding = ActivityMainBinding.inflate(layoutInflater)
        setContentView(binding.root)

        nativeEngine = NativeDisplayEngine()
        displayModeManager = DisplayModeManager(this)
        kdeBridge = org.zapexy.core.desktop.KdeDesktopBridge(this)
        nativeEngine.startCompositor(kdeBridge.getIpcDirPath())

        binding.surfaceView.engine = nativeEngine
        binding.surfaceView.onSurfaceSizeUpdated = { w, h ->
            currentSurfaceW = w
            currentSurfaceH = h
            runOnUiThread {
                binding.tvWindowTitle.text = "ZAPEXY Viewport — ${w}x${h}"
            }
        }

        setupDisplayModes()
        setupControls()
        setupWindowDragAndResize()
        applyLayoutMode(fullscreen = true)
        applyWorkload()
    }

    override fun onResume() {
        super.onResume()
        applySystemBarsVisibility()
        nativeEngine.setPaused(false)
        displayModeManager.startVsyncMonitor()
        startHudUpdater()
    }

    override fun onPause() {
        super.onPause()
        hudLoopJob?.cancel()
        displayModeManager.stopVsyncMonitor()
        nativeEngine.setPaused(true)
    }

    override fun onDestroy() {
        sweepJob?.cancel()
        uiScope.cancel()
        nativeEngine.release()
        super.onDestroy()
    }

    override fun onConfigurationChanged(newConfig: Configuration) {
        super.onConfigurationChanged(newConfig)
        applySystemBarsVisibility()
        if (!isFullscreenMode) {
            clampFloatingWindowToParent()
        }
    }

    private fun applySystemBarsVisibility() {
        val controller = WindowInsetsControllerCompat(window, binding.root)
        controller.systemBarsBehavior =
            WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
        if (isFullscreenMode) {
            controller.hide(WindowInsetsCompat.Type.systemBars())
        } else {
            controller.show(WindowInsetsCompat.Type.systemBars())
        }
    }

    private fun setupDisplayModes() {
        supportedModes = displayModeManager.getSupportedModes()
        val active = displayModeManager.getActiveMode()
        if (supportedModes.isNotEmpty()) {
            // Default to highest supported refresh rate at native resolution
            selectedModeIndex = 0
            val preferred = supportedModes[selectedModeIndex]
            displayModeManager.setPreferredDisplayMode(preferred.modeId)
            binding.surfaceView.applyRequestedFrameRate(preferred.refreshRate)
            binding.btnRefreshMode.text = "Refresh: ${preferred.shortLabel()}"
        } else if (active != null) {
            binding.surfaceView.applyRequestedFrameRate(active.refreshRate)
            binding.btnRefreshMode.text = "Refresh: ${active.shortLabel()}"
        }
    }

    private fun setupControls() {
        binding.btnToggleHud.setOnClickListener {
            isHudVisible = !isHudVisible
            binding.hudCard.visibility = if (isHudVisible) View.VISIBLE else View.GONE
            binding.btnToggleHud.text = if (isHudVisible) "Hide HUD" else "Show HUD"
        }

        binding.btnBackend.setOnClickListener {
            currentBackend = if (currentBackend == GraphicsBackend.VULKAN) {
                GraphicsBackend.OPENGLES
            } else {
                GraphicsBackend.VULKAN
            }
            binding.btnBackend.text = "Backend: ${currentBackend.label}"
            nativeEngine.setBackend(currentBackend)
        }

        binding.btnPresentMode.setOnClickListener {
            val next = (currentPresentMode.ordinal + 1) % PresentMode.entries.size
            currentPresentMode = PresentMode.entries[next]
            binding.btnPresentMode.text = "Mode: ${currentPresentMode.label}"
            nativeEngine.setPresentMode(currentPresentMode)
        }

        binding.btnRefreshMode.setOnClickListener {
            if (supportedModes.isEmpty()) {
                supportedModes = displayModeManager.getSupportedModes()
            }
            if (supportedModes.isNotEmpty()) {
                selectedModeIndex = (selectedModeIndex + 1) % supportedModes.size
                val mode = supportedModes[selectedModeIndex]
                displayModeManager.setPreferredDisplayMode(mode.modeId)
                binding.surfaceView.applyRequestedFrameRate(mode.refreshRate)
                binding.btnRefreshMode.text = "Refresh: ${mode.shortLabel()}"
                applyWorkload()
            }
        }

        binding.btnWindowMode.setOnClickListener {
            applyLayoutMode(!isFullscreenMode)
        }

        binding.btnPreset720p.setOnClickListener { resizeFloatingWindow(1280, 720) }
        binding.btnPreset1080p.setOnClickListener { resizeFloatingWindow(1920, 1080) }
        binding.btnPreset1600p.setOnClickListener { resizeFloatingWindow(2560, 1600) }

        binding.btnWorkload.setOnClickListener {
            workloadIndex = (workloadIndex + 1) % WorkloadPreset.entries.size
            applyWorkload()
        }

        binding.btnRunProbe.setOnClickListener {
            binding.tvProbeStatus.text = "Running AHB / EGLImage / Vulkan / ASurfaceControl probe..."
            uiScope.launch {
                withContext(Dispatchers.IO) {
                    nativeEngine.runAhbInteropProbe()
                }
                val diag = withContext(Dispatchers.IO) {
                    nativeEngine.getDiagnosticsJson()
                }
                val summary = formatProbeQuickSummary(diag)
                binding.tvProbeStatus.text = summary
            }
        }

        binding.btnBenchSweep.setOnClickListener {
            startBenchmarkSweep()
        }

        binding.btnProbeRoot.setOnClickListener {
            binding.tvProbeStatus.text = "Requesting KernelSU read-only KGSL/SELinux probe..."
            uiScope.launch {
                val res = withContext(Dispatchers.IO) {
                    HardwareReportExporter.runReadOnlyRootProbe()
                }
                lastRootProbe = res
                binding.tvProbeStatus.text = if (res.rootGranted) {
                    "Root probe OK (uid=0). Export/View Report for full KGSL & SELinux output."
                } else {
                    "Root probe: ${res.output.take(140)}"
                }
            }
        }

        binding.btnWaylandMode.setOnClickListener {
            isWaylandMode = !isWaylandMode
            if (isWaylandMode && currentBackend != GraphicsBackend.VULKAN) {
                currentBackend = GraphicsBackend.VULKAN
                binding.btnBackend.text = "Backend: ${currentBackend.label}"
                nativeEngine.setBackend(currentBackend)
            }
            nativeEngine.setCompositorMode(isWaylandMode)
            binding.btnWaylandMode.text = if (isWaylandMode) "Wayland: ON" else "Wayland: OFF"
            if (!isWaylandMode && isDemoClientOn) {
                isDemoClientOn = false
                nativeEngine.setDemoClientEnabled(false)
                binding.btnDemoClient.text = "WL Demo: OFF"
            }
            binding.tvProbeStatus.text = if (isWaylandMode) {
                "Stage 3 Compositor active! Tap WL Demo: ON or connect a Wayland client."
            } else {
                "Returned to Stage 0 Graphics Core benchmark scene."
            }
        }

        binding.btnDemoClient.setOnClickListener {
            isDemoClientOn = !isDemoClientOn
            if (isDemoClientOn && !isWaylandMode) {
                isWaylandMode = true
                currentBackend = GraphicsBackend.VULKAN
                binding.btnBackend.text = "Backend: ${currentBackend.label}"
                nativeEngine.setBackend(currentBackend)
                nativeEngine.setCompositorMode(true)
                binding.btnWaylandMode.text = "Wayland: ON"
            }
            nativeEngine.setDemoClientEnabled(isDemoClientOn)
            binding.btnDemoClient.text = if (isDemoClientOn) "WL Demo: ON" else "WL Demo: OFF"
            binding.tvProbeStatus.text = if (isDemoClientOn) {
                "Local Wayland client connected to wayland-zapexy. Touch screen to test wl_touch!"
            } else {
                "Local Wayland demo client disconnected."
            }
        }

        binding.btnProbeIpc.setOnClickListener {
            binding.tvProbeStatus.text = "Deploying bundled zapexy-rootd v0.4 & probing chroot Wayland IPC..."
            uiScope.launch {
                val res = withContext(Dispatchers.IO) {
                    val dep = kdeBridge.deployBundledRuntime()
                    if (!dep.ok) return@withContext dep
                    val probe = kdeBridge.probeChrootWaylandIpc()
                    val kde = kdeBridge.checkKdeStatus()
                    org.zapexy.core.desktop.ShellStepResult(
                        probe.ok,
                        probe.exitCode,
                        "=== DEPLOY ===\n${dep.output}\n\n=== WAYLAND IPC PROBE ===\n${probe.output}\n\n=== KDE STATUS ===\n${kde.output}"
                    )
                }
                binding.tvProbeStatus.text = if (res.ok) "IPC Probe OK! Cross-chroot socket ready." else "IPC Probe failed (see dialog)"
                showLogDialog("Stage 4 IPC & KDE Probe", res.output)
            }
        }

        binding.btnInstallKde.setOnClickListener {
            binding.btnInstallKde.isEnabled = false
            binding.tvProbeStatus.text = "Installing KDE Plasma 6 (Arch ARM64)... keep screen on (may take several minutes)."
            uiScope.launch {
                val res = withContext(Dispatchers.IO) {
                    kdeBridge.installKdePlasma()
                }
                binding.btnInstallKde.isEnabled = true
                binding.tvProbeStatus.text = if (res.ok) {
                    "KDE Plasma 6 installed! Tap Start KDE."
                } else {
                    "KDE install exited with ${res.exitCode} (see log dialog)."
                }
                showLogDialog("Stage 4 KDE Install Log", res.output)
            }
        }

        binding.btnStartKde.setOnClickListener {
            if (isKdeRunning) {
                binding.tvProbeStatus.text = "KDE Plasma session is already running."
                return@setOnClickListener
            }
            // Switch display engine to Wayland compositor mode and disconnect local demo window
            isWaylandMode = true
            isDemoClientOn = false
            currentBackend = GraphicsBackend.VULKAN
            binding.btnBackend.text = "Backend: ${currentBackend.label}"
            nativeEngine.setBackend(currentBackend)
            nativeEngine.setDemoClientEnabled(false)
            nativeEngine.setCompositorMode(true)
            binding.btnWaylandMode.text = "Wayland: ON"
            binding.btnDemoClient.text = "WL Demo: OFF"

            isKdeRunning = true
            binding.btnStartKde.isEnabled = false
            binding.tvProbeStatus.text = "Starting nested KDE Plasma 6 (wl_shm -> Vulkan)..."
            kdeSessionJob = uiScope.launch {
                val res = withContext(Dispatchers.IO) {
                    val dep = kdeBridge.deployBundledRuntime()
                    if (!dep.ok) return@withContext dep
                    kdeBridge.startKdeSession(useExperimentalKgsl = false)
                }
                isKdeRunning = false
                binding.btnStartKde.isEnabled = true
                binding.tvProbeStatus.text = "KDE session ended (exit=${res.exitCode})."
                if (!res.ok) {
                    showLogDialog("KDE Session Log", res.output)
                }
            }
        }

        binding.btnStopKde.setOnClickListener {
            binding.tvProbeStatus.text = "Stopping KDE Plasma 6 & unmounting chroot..."
            uiScope.launch {
                val res = withContext(Dispatchers.IO) {
                    kdeBridge.stopKdeSession()
                }
                kdeSessionJob?.cancel()
                kdeSessionJob = null
                isKdeRunning = false
                binding.btnStartKde.isEnabled = true
                binding.tvProbeStatus.text = if (res.ok) "KDE stopped & chroot unmounted." else "Stop: ${res.output.take(120)}"
            }
        }

        binding.btnExportReport.setOnClickListener {
            uiScope.launch {
                val diagJson = withContext(Dispatchers.IO) {
                    nativeEngine.getDiagnosticsJson()
                }
                val wlJson = withContext(Dispatchers.IO) {
                    nativeEngine.getCompositorStatsJson()
                }
                val exported = withContext(Dispatchers.IO) {
                    HardwareReportExporter.exportReport(
                        context = this@MainActivity,
                        nativeDiagnosticsJson = diagJson,
                        compositorStatsJson = wlJson,
                        displayModeManager = displayModeManager,
                        surfaceWidth = currentSurfaceW,
                        surfaceHeight = currentSurfaceH,
                        isFullscreen = isFullscreenMode,
                        rootProbe = lastRootProbe,
                        sweepLog = lastSweepLog
                    )
                }
                binding.tvProbeStatus.text = "Saved: ${exported.markdownFile.absolutePath}"
                showReportDialog(exported.markdownContent, exported.markdownFile.absolutePath)
            }
        }
    }

    private fun applyWorkload() {
        val preset = WorkloadPreset.entries[workloadIndex]
        val targetHz = supportedModes.getOrNull(selectedModeIndex)?.refreshRate
            ?: displayModeManager.getActiveMode()?.refreshRate
            ?: 60f
        binding.btnWorkload.text = "Load: ${preset.label}"
        nativeEngine.setWorkloadConfig(preset.windows, preset.octaves, targetHz)
    }

    private fun applyLayoutMode(fullscreen: Boolean) {
        isFullscreenMode = fullscreen
        nativeEngine.setOutputFullscreen(fullscreen)
        applySystemBarsVisibility()

        val lp = FrameLayout.LayoutParams(
            FrameLayout.LayoutParams.MATCH_PARENT,
            FrameLayout.LayoutParams.MATCH_PARENT
        )
        if (fullscreen) {
            binding.btnWindowMode.text = "View: Fullscreen"
            binding.windowTitleBar.visibility = View.GONE
            binding.resizeHandle.visibility = View.GONE
            binding.windowPresetsRow.visibility = View.GONE
            binding.windowContainer.background = null
            binding.windowContainer.setPadding(0, 0, 0, 0)
            binding.windowContainer.layoutParams = lp
        } else {
            binding.btnWindowMode.text = "View: Windowed"
            binding.windowTitleBar.visibility = View.VISIBLE
            binding.resizeHandle.visibility = View.VISIBLE
            binding.windowPresetsRow.visibility = View.VISIBLE
            binding.windowContainer.background =
                ContextCompat.getDrawable(this, R.drawable.window_frame_bg)
            binding.windowContainer.setPadding(4, 4, 4, 4)

            val rootW = max(960, binding.rootCanvas.width)
            val rootH = max(640, binding.rootCanvas.height)
            val winW = min((rootW * 0.72).roundToInt(), 1920)
            val winH = min((rootH * 0.72).roundToInt(), 1120)
            val winLp = FrameLayout.LayoutParams(winW, winH).apply {
                gravity = Gravity.TOP or Gravity.START
                leftMargin = max(16, (rootW - winW) / 2)
                topMargin = max(48, (rootH - winH) / 2)
            }
            binding.windowContainer.layoutParams = winLp
        }
    }

    private fun resizeFloatingWindow(targetSurfaceW: Int, targetSurfaceH: Int) {
        if (isFullscreenMode) {
            applyLayoutMode(false)
        }
        val titleH = binding.windowTitleBar.height.takeIf { it > 0 } ?: 72
        val rootW = max(640, binding.rootCanvas.width)
        val rootH = max(480, binding.rootCanvas.height)
        val w = targetSurfaceW.coerceIn(480, rootW)
        val h = (targetSurfaceH + titleH).coerceIn(380, rootH)

        val lp = (binding.windowContainer.layoutParams as FrameLayout.LayoutParams).apply {
            width = w
            height = h
            leftMargin = leftMargin.coerceIn(0, max(0, rootW - w))
            topMargin = topMargin.coerceIn(0, max(0, rootH - h))
        }
        binding.windowContainer.layoutParams = lp
    }

    private fun clampFloatingWindowToParent() {
        val rootW = binding.rootCanvas.width
        val rootH = binding.rootCanvas.height
        if (rootW <= 0 || rootH <= 0) return
        val lp = binding.windowContainer.layoutParams as? FrameLayout.LayoutParams ?: return
        lp.width = lp.width.coerceIn(480, rootW)
        lp.height = lp.height.coerceIn(360, rootH)
        lp.leftMargin = lp.leftMargin.coerceIn(0, max(0, rootW - lp.width))
        lp.topMargin = lp.topMargin.coerceIn(0, max(0, rootH - lp.height))
        binding.windowContainer.layoutParams = lp
    }

    @SuppressLint("ClickableViewAccessibility")
    private fun setupWindowDragAndResize() {
        var dragStartX = 0f
        var dragStartY = 0f
        var startMarginL = 0
        var startMarginT = 0

        binding.windowTitleBar.setOnTouchListener { _, event ->
            if (isFullscreenMode) return@setOnTouchListener false
            val lp = binding.windowContainer.layoutParams as FrameLayout.LayoutParams
            when (event.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    dragStartX = event.rawX
                    dragStartY = event.rawY
                    startMarginL = lp.leftMargin
                    startMarginT = lp.topMargin
                    true
                }
                MotionEvent.ACTION_MOVE -> {
                    val dx = (event.rawX - dragStartX).roundToInt()
                    val dy = (event.rawY - dragStartY).roundToInt()
                    val maxL = max(0, binding.rootCanvas.width - lp.width)
                    val maxT = max(0, binding.rootCanvas.height - lp.height)
                    lp.leftMargin = (startMarginL + dx).coerceIn(0, maxL)
                    lp.topMargin = (startMarginT + dy).coerceIn(0, maxT)
                    binding.windowContainer.layoutParams = lp
                    true
                }
                else -> false
            }
        }

        var resizeStartX = 0f
        var resizeStartY = 0f
        var startW = 0
        var startH = 0

        binding.resizeHandle.setOnTouchListener { _, event ->
            if (isFullscreenMode) return@setOnTouchListener false
            val lp = binding.windowContainer.layoutParams as FrameLayout.LayoutParams
            when (event.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    resizeStartX = event.rawX
                    resizeStartY = event.rawY
                    startW = lp.width
                    startH = lp.height
                    true
                }
                MotionEvent.ACTION_MOVE -> {
                    val dx = (event.rawX - resizeStartX).roundToInt()
                    val dy = (event.rawY - resizeStartY).roundToInt()
                    val maxW = max(480, binding.rootCanvas.width - lp.leftMargin)
                    val maxH = max(360, binding.rootCanvas.height - lp.topMargin)
                    lp.width = (startW + dx).coerceIn(480, maxW)
                    lp.height = (startH + dy).coerceIn(360, maxH)
                    binding.windowContainer.layoutParams = lp
                    true
                }
                else -> false
            }
        }
    }

    private fun startHudUpdater() {
        hudLoopJob?.cancel()
        hudLoopJob = uiScope.launch {
            while (isActive) {
                val s = withContext(Dispatchers.Default) { nativeEngine.getHudSummary() }
                val mode = displayModeManager.getActiveMode()
                val rot = displayModeManager.getRotationDegrees()
                val vsyncHz = displayModeManager.measuredDisplayHz

                if (s.isAdreno650) {
                    binding.tvGpuBadge.text = "ADRENO 650 OK"
                    binding.tvGpuBadge.setTextColor(
                        ContextCompat.getColor(this@MainActivity, R.color.zapexy_emerald)
                    )
                } else {
                    binding.tvGpuBadge.text = "GPU DETECTED"
                    binding.tvGpuBadge.setTextColor(
                        ContextCompat.getColor(this@MainActivity, R.color.zapexy_amber)
                    )
                }

                val gpuMsStr = if (s.gpuTimingSupported) {
                    String.format(Locale.US, "%.3f ms", s.gpuMs)
                } else {
                    "N/A"
                }

                val modeStr = mode?.let { "${it.width}x${it.height}@${it.refreshRate.roundToInt()}Hz" }
                    ?: "unknown"

                val hudText = buildString {
                    appendLine("GPU      : ${s.gpu}")
                    appendLine("Backend  : ${s.backend} | Present: ${s.presentMode}")
                    appendLine("Viewport : ${s.width}x${s.height} | Rot: ${rot}°")
                    appendLine(
                        String.format(
                            Locale.US,
                            "Display  : %s | VSync: %.1f Hz",
                            modeStr,
                            vsyncHz
                        )
                    )
                    appendLine(
                        String.format(
                            Locale.US,
                            "FPS      : %.1f | Avg: %.2f ms (σ=%.2f ms)",
                            s.fps,
                            s.avgIntervalMs,
                            s.jitterMs
                        )
                    )
                    appendLine(
                        String.format(
                            Locale.US,
                            "Pacing   : P95=%.2f ms | P99=%.2f ms | Miss=%d",
                            s.p95Ms,
                            s.p99Ms,
                            s.missedFrames
                        )
                    )
                    append(
                        String.format(
                            Locale.US,
                            "Timing   : CPU=%.3f ms | HW GPU=%s | Fr=%d",
                            s.cpuMs,
                            gpuMsStr,
                            s.totalFrames
                        )
                    )
                    if (isWaylandMode) {
                        appendLine()
                        try {
                            val wl = org.json.JSONObject(nativeEngine.getCompositorStatsJson())
                            append(
                                String.format(
                                    Locale.US,
                                    "Wayland  : clients=%d surf=%d commits=%d touch=%d\nTitle    : %s",
                                    wl.optInt("clients"),
                                    wl.optInt("surfaces"),
                                    wl.optLong("commits"),
                                    wl.optLong("inputs"),
                                    wl.optString("title", "-")
                                )
                            )
                        } catch (_: Exception) {
                            append("Wayland  : initializing...")
                        }
                    }
                    if (s.error.isNotEmpty()) {
                        appendLine()
                        append("Error    : ${s.error}")
                    }
                }
                binding.tvTelemetry.text = hudText
                delay(200L)
            }
        }
    }

    private fun startBenchmarkSweep() {
        if (sweepJob?.isActive == true) return
        val prevBackend = currentBackend
        val prevMode = currentPresentMode

        sweepJob = uiScope.launch {
            binding.btnBenchSweep.isEnabled = false
            val log = StringBuilder()

            suspend fun samplePhase(label: String, backend: GraphicsBackend, mode: PresentMode) {
                currentBackend = backend
                currentPresentMode = mode
                binding.btnBackend.text = "Backend: ${backend.label}"
                binding.btnPresentMode.text = "Mode: ${mode.label}"
                nativeEngine.setBackend(backend)
                nativeEngine.setPresentMode(mode)
                binding.tvProbeStatus.text = "Sweep: $label (warming 0.7s, sampling 2.0s)..."
                delay(700L)
                delay(2000L)
                val s = nativeEngine.getHudSummary()
                log.appendLine(
                    String.format(
                        Locale.US,
                        "%-22s | %6.1f FPS | avg=%6.2fms p99=%6.2fms | cpu=%5.2fms gpu=%5.2fms | %dx%d",
                        label,
                        s.fps,
                        s.avgIntervalMs,
                        s.p99Ms,
                        s.cpuMs,
                        s.gpuMs,
                        s.width,
                        s.height
                    )
                )
            }

            samplePhase("Vulkan FIFO (VSync)", GraphicsBackend.VULKAN, PresentMode.FIFO)
            samplePhase("Vulkan Uncapped", GraphicsBackend.VULKAN, PresentMode.IMMEDIATE)
            samplePhase("GLES 3.2 VSync", GraphicsBackend.OPENGLES, PresentMode.FIFO)

            lastSweepLog = log.toString()

            currentBackend = prevBackend
            currentPresentMode = prevMode
            binding.btnBackend.text = "Backend: ${prevBackend.label}"
            binding.btnPresentMode.text = "Mode: ${prevMode.label}"
            nativeEngine.setBackend(prevBackend)
            nativeEngine.setPresentMode(prevMode)

            binding.btnBenchSweep.isEnabled = true
            binding.tvProbeStatus.text = "Sweep complete! Tap Inspect & Export Report for results."
        }
    }

    private fun formatProbeQuickSummary(diagJson: String): String {
        return try {
            val ahb = org.json.JSONObject(diagJson).optJSONObject("ahbInteropProbe")
                ?: return "Probe returned no AHB section"
            "AHB=${ahb.optBoolean("ahbAllocateOk")} | " +
                "EGLImg=${ahb.optBoolean("eglImageImportOk")} | " +
                "VkAHB=${ahb.optBoolean("vulkanAhbImportOk")} | " +
                "VkDmaBuf=${ahb.optBoolean("vulkanDmaBufPropsSupported")} | " +
                "SurfaceCtrl=${ahb.optBoolean("surfaceControlTxOk")}"
        } catch (e: Exception) {
            "Probe parse error: ${e.message}"
        }
    }

    private fun showReportDialog(markdown: String, filePath: String) {
        val tv = TextView(this).apply {
            text = markdown
            textSize = 11f
            typeface = android.graphics.Typeface.MONOSPACE
            setPadding(36, 24, 36, 24)
            setTextIsSelectable(true)
        }
        val scroll = ScrollView(this).apply { addView(tv) }
        AlertDialog.Builder(this)
            .setTitle("Stage 3 Report ($filePath)")
            .setView(scroll)
            .setPositiveButton("Close", null)
            .show()
    }

    private fun showLogDialog(title: String, body: String) {
        val tv = TextView(this).apply {
            text = body.takeLast(12000)
            textSize = 10.5f
            typeface = android.graphics.Typeface.MONOSPACE
            setPadding(36, 24, 36, 24)
            setTextIsSelectable(true)
        }
        val scroll = ScrollView(this).apply { addView(tv) }
        AlertDialog.Builder(this)
            .setTitle(title)
            .setView(scroll)
            .setPositiveButton("Close", null)
            .show()
    }
}
