package me.weishu.kernelsu.ui.screen.settings

import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.platform.LocalContext
import kotlinx.coroutines.launch
import androidx.compose.runtime.getValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.input.nestedscroll.nestedScroll
import androidx.compose.ui.platform.LocalLayoutDirection
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.LayoutDirection
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import androidx.lifecycle.viewmodel.compose.viewModel
import me.weishu.kernelsu.R
import me.weishu.kernelsu.ui.component.bottombar.miuixPageHorizontalInsets
import me.weishu.kernelsu.ui.navigation3.LocalNavigator
import me.weishu.kernelsu.ui.theme.LocalEnableBlur
import me.weishu.kernelsu.ui.util.overScrollTopAppBar
import me.weishu.kernelsu.ui.util.rememberBlurBackdrop
import me.weishu.kernelsu.ui.util.shouldShowSplitPane
import me.weishu.kernelsu.ui.viewmodel.SettingsViewModel
import top.yukonga.miuix.kmp.basic.Card
import top.yukonga.miuix.kmp.basic.Icon
import top.yukonga.miuix.kmp.basic.MiuixScrollBehavior
import top.yukonga.miuix.kmp.basic.Scaffold
import top.yukonga.miuix.kmp.blur.layerBackdrop
import top.yukonga.miuix.kmp.glass.GlassIconButton
import top.yukonga.miuix.kmp.glass.GlassTopAppBar
import top.yukonga.miuix.kmp.icon.MiuixIcons
import top.yukonga.miuix.kmp.icon.symbol.ChevronBackward
import top.yukonga.miuix.kmp.preference.SwitchPreference
import top.yukonga.miuix.kmp.symbol.toImageVector
import top.yukonga.miuix.kmp.theme.MiuixTheme.colorScheme
import top.yukonga.miuix.kmp.utils.scrollEndHaptic

@Composable
fun FeatureSettingsMiuixScreen() {
    val navigator = LocalNavigator.current
    val viewModel = viewModel<SettingsViewModel>()
    val uiState by viewModel.uiState.collectAsStateWithLifecycle()
    val scrollBehavior = MiuixScrollBehavior()
    val enableBlurState = LocalEnableBlur.current
    val backdrop = rememberBlurBackdrop(enableBlurState)

    Scaffold(
        topBar = {
            GlassTopAppBar(
                backdrop = backdrop,
                progressiveBlur = true,
                expandable = !shouldShowSplitPane(),
                title = stringResource(R.string.settings_features),
                navigationIcon = {
                    GlassIconButton(onClick = { navigator.pop() }) {
                        val layoutDirection = LocalLayoutDirection.current
                        Icon(
                            modifier = Modifier.size(28.dp).graphicsLayer {
                                if (layoutDirection == LayoutDirection.Rtl) scaleX = -1f
                            },
                            imageVector = MiuixIcons.Symbol.ChevronBackward.toImageVector(),
                            contentDescription = null,
                            tint = colorScheme.onBackground
                        )
                    }
                },
                scrollBehavior = scrollBehavior
            )
        },
        popupHost = { },
        contentWindowInsets = miuixPageHorizontalInsets(),
    ) { innerPadding ->
        Box(modifier = if (backdrop != null) Modifier.layerBackdrop(backdrop) else Modifier) {
            LazyColumn(
                modifier = Modifier
                    .fillMaxHeight()
                    .scrollEndHaptic()
                    .overScrollTopAppBar(scrollBehavior)
                    .nestedScroll(scrollBehavior.nestedScrollConnection)
                    .padding(horizontal = 12.dp),
                contentPadding = innerPadding,
                overscrollEffect = null,
            ) {
                item {
                    Card(
                        modifier = Modifier
                            .fillMaxWidth()
                            .padding(top = 12.dp),
                    ) {
                        val selinuxHideSummary = when (uiState.selinuxHideStatus) {
                            "unsupported" -> stringResource(id = R.string.feature_status_unsupported_summary)
                            "managed" -> stringResource(id = R.string.feature_status_managed_summary)
                            "forced" -> stringResource(id = R.string.feature_status_forced_summary)
                            else -> stringResource(id = R.string.settings_selinux_hide_summary)
                        }
                        SwitchPreference(
                            title = stringResource(id = R.string.settings_selinux_hide),
                            summary = selinuxHideSummary,
                            checked = uiState.isSelinuxHideEnabled,
                            onCheckedChange = viewModel::setSelinuxHideEnabled,
                            enabled = uiState.selinuxHideStatus == "supported"
                        )
                        val avcSpoofSummary = when (uiState.avcSpoofStatus) {
                            "unsupported" -> stringResource(id = R.string.feature_status_unsupported_summary)
                            "managed" -> stringResource(id = R.string.feature_status_managed_summary)
                            "forced" -> stringResource(id = R.string.feature_status_forced_summary)
                            else -> stringResource(id = R.string.settings_avc_spoof_summary)
                        }
                        SwitchPreference(
                            title = stringResource(id = R.string.settings_avc_spoof),
                            summary = avcSpoofSummary,
                            checked = uiState.isAvcSpoofEnabled,
                            onCheckedChange = viewModel::setAvcSpoofEnabled,
                            enabled = uiState.avcSpoofStatus == "supported"
                        )
                        val hideMountsSummary = when (uiState.hideMountsStatus) {
                            "unsupported" -> stringResource(id = R.string.feature_status_unsupported_summary)
                            "managed" -> stringResource(id = R.string.feature_status_managed_summary)
                            "forced" -> stringResource(id = R.string.feature_status_forced_summary)
                            else -> stringResource(id = R.string.settings_hide_mounts_summary)
                        }
                        SwitchPreference(
                            title = stringResource(id = R.string.settings_hide_mounts),
                            summary = hideMountsSummary,
                            checked = uiState.isHideMountsEnabled,
                            onCheckedChange = viewModel::setHideMountsEnabled,
                            enabled = uiState.hideMountsStatus == "supported"
                        )
                        val dynContext = LocalContext.current
                        val dynScope = rememberCoroutineScope()
                        var dynEnabled by remember { mutableStateOf<Boolean?>(null) }
                        LaunchedEffect(Unit) { dynEnabled = isDynamicManagerConfigured() }
                        SwitchPreference(
                            title = stringResource(id = R.string.dynamic_manager),
                            summary = if (dynEnabled == true) {
                                stringResource(id = R.string.dynamic_manager_enabled_summary)
                            } else {
                                stringResource(id = R.string.dynamic_manager_summary)
                            },
                            checked = dynEnabled == true,
                            onCheckedChange = { checked ->
                                dynEnabled = checked
                                dynScope.launch {
                                    setDynamicManagerEnabled(dynContext, checked)
                                    dynEnabled = isDynamicManagerConfigured()
                                }
                            }
                        )
                    }
                }
            }
        }
    }
}
