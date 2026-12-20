package me.weishu.kernelsu.ui.screen.settings

import android.content.pm.PackageInfo
import me.weishu.kernelsu.ui.util.runKsudCommand
import java.util.zip.ZipFile

/** The package name of the app currently accepted as dynamic manager, or null. */
suspend fun getDynamicManagerPackage(): String? {
    val out = runKsudCommand("dynamic-manager get")
    val sizeLine = out.lineSequence().firstOrNull { it.trim().startsWith("size:") } ?: return null
    val size = sizeLine.substringAfter(':').trim().toIntOrNull() ?: return null
    if (size <= 0) return null
    return out.lineSequence()
        .firstOrNull { it.trim().startsWith("package:") }
        ?.substringAfter(':')
        ?.trim()
        ?.takeIf { it.isNotEmpty() }
}

/** Whether a dynamic manager signature is currently registered in the kernel. */
suspend fun isDynamicManagerConfigured(): Boolean = getDynamicManagerPackage() != null

/** A root manager is an APK that ships the ksud daemon (libksud.so) as a native library. */
fun isRootManagerApk(packageInfo: PackageInfo): Boolean = runCatching {
    val apkPath = packageInfo.applicationInfo?.sourceDir ?: return@runCatching false
    ZipFile(apkPath).use { zip ->
        zip.entries().asSequence().any { it.name.endsWith("/libksud.so") }
    }
}.getOrDefault(false)

/** Register the APK as the kernel dynamic manager; true when the kernel now accepts this package. */
suspend fun setDynamicManagerApk(packageInfo: PackageInfo): Boolean {
    val apkPath = packageInfo.applicationInfo?.sourceDir ?: return false
    runKsudCommand("dynamic-manager set-apk $apkPath")
    return getDynamicManagerPackage() == packageInfo.packageName
}

/** Clear the kernel's dynamic manager registration; true when no manager is registered anymore. */
suspend fun clearDynamicManager(): Boolean {
    runKsudCommand("dynamic-manager clear")
    return getDynamicManagerPackage() == null
}
