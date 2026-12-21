package org.zapexy.core.desktop

import android.content.Context
import java.io.File
import java.util.concurrent.TimeUnit

data class ShellStepResult(
    val ok: Boolean,
    val exitCode: Int,
    val output: String
)

/**
 * Controlled Stage 4 bridge between ZAPEXY Android APK and the bundled
 * `zapexy-rootd` ARM64 supervisor (allow-listed actions only — never arbitrary shell strings).
 */
class KdeDesktopBridge(private val context: Context) {

    private val rootdBinPath = "/data/local/zapexy/bin/zapexy-rootd"
    private val overlayPath = "/data/local/zapexy/cache/zapexy-pipa-kde-overlay-arm64.tar.zst"
    private val ipcDir: File = File(context.filesDir, "zapexy_ipc").apply { mkdirs() }

    fun getIpcDirPath(): String = ipcDir.absolutePath

    /**
     * Extracts bundled `zapexy-rootd-arm64` and `zapexy-pipa-kde-overlay-arm64.tar.zst`
     * from APK assets into app cache and installs them under `/data/local/zapexy/` via KernelSU.
     */
    fun deployBundledRuntime(): ShellStepResult {
        return try {
            val cacheDir = File(context.cacheDir, "zapexy_deploy").apply { mkdirs() }
            val localRootd = File(cacheDir, "zapexy-rootd-arm64")
            val localOverlay = File(cacheDir, "zapexy-pipa-kde-overlay-arm64.tar.zst")
            val localOverlaySha = File(cacheDir, "zapexy-pipa-kde-overlay-arm64.tar.zst.sha256")

            copyAsset("zapexy-rootd-arm64", localRootd)
            copyAsset("zapexy-pipa-kde-overlay-arm64.tar.zst", localOverlay)
            copyAsset("zapexy-pipa-kde-overlay-arm64.tar.zst.sha256", localOverlaySha)

            val expectedSha = localOverlaySha.readText().trim().split(Regex("\\s+")).firstOrNull().orEmpty()
            if (expectedSha.length != 64) {
                return ShellStepResult(false, -1, "Invalid bundled overlay SHA-256 checksum")
            }

            // Fixed deployment sequence copying verified bundled artifacts into /data/local/zapexy
            val cmd = buildString {
                append("export PATH=\"/data/data/com.termux/files/usr/bin:\$PATH\"; ")
                append("mkdir -p /data/local/zapexy/bin /data/local/zapexy/cache && ")
                append("cp '${localRootd.absolutePath}' '${rootdBinPath}' && ")
                append("chmod 0755 '${rootdBinPath}' && ")
                append("cp '${localOverlay.absolutePath}' '${overlayPath}' && ")
                append("chmod 0644 '${overlayPath}' && ")
                append("'${rootdBinPath}' apply-overlay --archive '${overlayPath}' --sha256 '${expectedSha}' && ")
                append("'${rootdBinPath}' status")
            }
            runSuFixed(cmd, timeoutSeconds = 60)
        } catch (t: Throwable) {
            ShellStepResult(false, -1, "Deploy failed: ${t.message}")
        }
    }

    fun probeChrootWaylandIpc(): ShellStepResult {
        val cmd = "'${rootdBinPath}' mount --ipc-dir '${ipcDir.absolutePath}' && " +
            "'${rootdBinPath}' exec --action wl-probe --ipc-dir '${ipcDir.absolutePath}'"
        return runSuFixed(cmd, timeoutSeconds = 30)
    }

    fun checkKdeStatus(): ShellStepResult {
        val cmd = "'${rootdBinPath}' status && " +
            "'${rootdBinPath}' mount --ipc-dir '${ipcDir.absolutePath}' && " +
            "'${rootdBinPath}' exec --action kde-status --ipc-dir '${ipcDir.absolutePath}'"
        return runSuFixed(cmd, timeoutSeconds = 30)
    }

    fun installKdePlasma(): ShellStepResult {
        val deploy = deployBundledRuntime()
        if (!deploy.ok) return deploy
        val cmd = "'${rootdBinPath}' mount --ipc-dir '${ipcDir.absolutePath}' && " +
            "'${rootdBinPath}' exec --action install-kde --ipc-dir '${ipcDir.absolutePath}'"
        return runSuFixed(cmd, timeoutSeconds = 1800)
    }

    fun startKdeSession(useExperimentalKgsl: Boolean = false): ShellStepResult {
        val action = if (useExperimentalKgsl) "start-kde-kgsl" else "start-kde"
        val cmd = "'${rootdBinPath}' mount --ipc-dir '${ipcDir.absolutePath}' && " +
            "'${rootdBinPath}' exec --action ${action} --ipc-dir '${ipcDir.absolutePath}'"
        return runSuFixed(cmd, timeoutSeconds = 86400)
    }

    fun stopKdeSession(): ShellStepResult {
        val cmd = "'${rootdBinPath}' exec --action stop-kde --ipc-dir '${ipcDir.absolutePath}'; " +
            "'${rootdBinPath}' stop"
        return runSuFixed(cmd, timeoutSeconds = 30)
    }

    private fun copyAsset(assetName: String, outFile: File) {
        context.assets.open(assetName).use { input ->
            outFile.outputStream().use { output ->
                input.copyTo(output)
            }
        }
    }

    private fun runSuFixed(command: String, timeoutSeconds: Long): ShellStepResult {
        return try {
            val proc = ProcessBuilder("su", "-c", command)
                .redirectErrorStream(true)
                .start()
            val finished = proc.waitFor(timeoutSeconds, TimeUnit.SECONDS)
            if (!finished) {
                proc.destroyForcibly()
                return ShellStepResult(false, -1, "Timed out after ${timeoutSeconds}s")
            }
            val text = proc.inputStream.bufferedReader().readText().trim()
            val code = proc.exitValue()
            ShellStepResult(code == 0, code, text.ifEmpty { "exit=$code" })
        } catch (t: Throwable) {
            ShellStepResult(false, -1, "su invocation failed: ${t.message}")
        }
    }
}
