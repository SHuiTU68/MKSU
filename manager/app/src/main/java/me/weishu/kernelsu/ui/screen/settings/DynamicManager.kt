package me.weishu.kernelsu.ui.screen.settings

import android.content.Context
import me.weishu.kernelsu.ui.util.runKsudCommand

/** Whether a dynamic manager signature is currently registered in the kernel. */
suspend fun isDynamicManagerConfigured(): Boolean {
    val out = runKsudCommand("dynamic-manager get")
    val sizeLine = out.lineSequence().firstOrNull { it.trim().startsWith("size:") } ?: return false
    val size = sizeLine.substringAfter(':').trim().toIntOrNull() ?: return false
    return size > 0
}

/**
 * Register the current manager APK as a dynamic manager, or clear it.
 * Returns the command output (for diagnostics).
 */
suspend fun setDynamicManagerEnabled(context: Context, enabled: Boolean): String {
    return if (enabled) {
        val apk = context.applicationInfo.sourceDir
        runKsudCommand("dynamic-manager set-apk $apk")
    } else {
        runKsudCommand("dynamic-manager clear")
    }
}
