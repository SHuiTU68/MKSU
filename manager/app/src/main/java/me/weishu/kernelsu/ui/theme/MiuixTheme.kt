package me.weishu.kernelsu.ui.theme

import android.app.Activity
import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.material3.dynamicDarkColorScheme
import androidx.compose.material3.dynamicLightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.remember
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.core.view.WindowInsetsControllerCompat
import com.itos.coui.theme.CouiColorScheme
import com.itos.coui.theme.CouiTheme
import com.materialkolor.dynamiccolor.ColorSpec
import me.weishu.kernelsu.ui.webui.MonetColorsProvider
import top.yukonga.miuix.kmp.theme.ColorSchemeMode
import top.yukonga.miuix.kmp.theme.Colors
import top.yukonga.miuix.kmp.theme.MiuixTheme
import top.yukonga.miuix.kmp.theme.ThemeColorSpec
import top.yukonga.miuix.kmp.theme.ThemeController
import top.yukonga.miuix.kmp.theme.ThemePaletteStyle

@Composable
fun MiuixKernelSUTheme(
    appSettings: AppSettings,
    content: @Composable () -> Unit
) {
    val context = LocalContext.current
    val systemDarkTheme = isSystemInDarkTheme()
    val darkTheme = appSettings.colorMode.isDark || (appSettings.colorMode.isSystem && systemDarkTheme)
    val controller = rememberMiuixThemeController(appSettings, darkTheme)

    MiuixTheme(
        controller = controller,
        content = {
            LaunchedEffect(darkTheme) {
                val window = (context as? Activity)?.window ?: return@LaunchedEffect
                WindowInsetsControllerCompat(window, window.decorView).apply {
                    isAppearanceLightStatusBars = !darkTheme
                    isAppearanceLightNavigationBars = !darkTheme
                }
            }
            val colors = MiuixTheme.colorScheme
            val pureBlack = appSettings.miuixPureBlack && appSettings.colorMode.isMonet && darkTheme
            val materialScheme = rememberKernelSUColorScheme(
                seedColor = if (appSettings.keyColor == 0) Color.Unspecified else Color(appSettings.keyColor),
                isDark = darkTheme,
                isAmoled = appSettings.colorMode.isAmoled,
                paletteStyle = appSettings.paletteStyle,
                colorSpec = appSettings.colorSpec,
            )
            val effectiveColors = if (pureBlack) colors.withPureBlackBackground() else colors
            MiuixTheme(colors = effectiveColors) {
                // COUIX: the Miuix look with FinaSU's COUI component layer on top. Feed the
                // current Miuix palette into COUI so COUIX lists follow the app theme, key
                // colour and pure-black mode instead of falling back to COUI's fixed presets.
                CouiTheme(
                    darkTheme = darkTheme,
                    colorScheme = effectiveColors.toCouiColorScheme(),
                ) {
                    androidx.compose.material3.MaterialTheme(colorScheme = materialScheme) {
                        MonetColorsProvider.UpdateCss()
                        content()
                    }
                }
            }
        }
    )
}

@Composable
internal fun rememberMiuixThemeController(appSettings: AppSettings, darkTheme: Boolean): ThemeController {
    val context = LocalContext.current
    val seed = when {
        appSettings.keyColor != 0 -> Color(appSettings.keyColor)
        appSettings.colorMode.isMonet ->
            (if (darkTheme) dynamicDarkColorScheme(context) else dynamicLightColorScheme(context)).primary
        else -> null
    }
    return remember(appSettings, darkTheme, seed) {
        ThemeController(
            colorSchemeMode = when (appSettings.colorMode) {
                ColorMode.SYSTEM -> ColorSchemeMode.System
                ColorMode.LIGHT -> ColorSchemeMode.Light
                ColorMode.DARK -> ColorSchemeMode.Dark
                ColorMode.MONET_SYSTEM -> ColorSchemeMode.MonetSystem
                ColorMode.MONET_LIGHT -> ColorSchemeMode.MonetLight
                ColorMode.MONET_DARK, ColorMode.DARK_AMOLED -> ColorSchemeMode.MonetDark
            },
            keyColor = seed,
            isDark = darkTheme,
            paletteStyle = ThemePaletteStyle.valueOf(appSettings.paletteStyle.name),
            colorSpec = if (appSettings.colorSpec.effectiveFor(appSettings.paletteStyle) == ColorSpec.SpecVersion.SPEC_2025) {
                ThemeColorSpec.Spec2025
            } else {
                ThemeColorSpec.Spec2021
            },
        )
    }
}

internal fun Colors.withPureBlackBackground(): Colors = copy(background = Color.Black, surface = Color.Black)

private fun Colors.toCouiColorScheme(): CouiColorScheme = CouiColorScheme(
    accent = primary,
    onAccent = onPrimary,
    surface = surface,
    container = surfaceContainerHigh,
    onSurface = onSurface,
    onSurfaceVariant = onSurfaceVariantSummary,
    outlineVariant = dividerLine,
    accentOnSurface = primary,
    menuSurface = surfaceContainerHigh,
    checkboxAccent = primary,
    menuCheckboxAccent = primary,
    background = background,
    card = surfaceContainer,
)
