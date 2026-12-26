package me.weishu.kernelsu.ui.screen.settings

import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.runtime.Composable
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
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Folder
import androidx.compose.material.icons.filled.FolderOff
import androidx.compose.material.icons.filled.Security
import me.weishu.kernelsu.ui.navigation3.LocalNavigator
import me.weishu.kernelsu.ui.navigation3.Route
import me.weishu.kernelsu.ui.theme.LocalEnableBlur
import me.weishu.kernelsu.ui.util.overScrollTopAppBar
import me.weishu.kernelsu.ui.util.rememberBlurBackdrop
import me.weishu.kernelsu.ui.util.shouldShowSplitPane
import me.weishu.kernelsu.ui.viewmodel.SettingsViewModel
import me.weishu.kernelsu.ui.component.couix.CouixGroup
import me.weishu.kernelsu.ui.component.couix.CouixItem
import me.weishu.kernelsu.ui.component.couix.CouixSwitchItem
import top.yukonga.miuix.kmp.basic.Icon
import top.yukonga.miuix.kmp.basic.MiuixScrollBehavior
import top.yukonga.miuix.kmp.basic.Scaffold
import top.yukonga.miuix.kmp.blur.layerBackdrop
import top.yukonga.miuix.kmp.glass.GlassIconButton
import top.yukonga.miuix.kmp.glass.GlassTopAppBar
import top.yukonga.miuix.kmp.icon.MiuixIcons
import top.yukonga.miuix.kmp.icon.symbol.ChevronBackward
import top.yukonga.miuix.kmp.symbol.toImageVector
import top.yukonga.miuix.kmp.theme.MiuixTheme.colorScheme
import top.yukonga.miuix.kmp.utils.scrollEndHaptic
import androidx.compose.foundation.lazy.rememberLazyListState
import me.weishu.kernelsu.ui.component.couix.LingdongHost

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
            val listState = rememberLazyListState()
            LingdongHost(listState = listState) {
            LazyColumn(
                state = listState,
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
                    CouixGroup(
                        modifier = Modifier
                            .fillMaxWidth()
                            .padding(top = 12.dp, start = 4.dp, end = 4.dp),
                    ) {
                        item {
                            val selinuxHideSummary = when (uiState.selinuxHideStatus) {
                                "unsupported" -> stringResource(id = R.string.feature_status_unsupported_summary)
                                "managed" -> stringResource(id = R.string.feature_status_managed_summary)
                                "forced" -> stringResource(id = R.string.feature_status_forced_summary)
                                else -> stringResource(id = R.string.settings_selinux_hide_summary)
                            }
                            CouixSwitchItem(
                                title = stringResource(id = R.string.settings_selinux_hide),
                                summary = selinuxHideSummary,
                                icon = Icons.Filled.Security,
                                checked = uiState.isSelinuxHideEnabled,
                                onCheckedChange = viewModel::setSelinuxHideEnabled,
                                enabled = uiState.selinuxHideStatus == "supported",
                            )
                        }
                        item {
                            val avcSpoofSummary = when (uiState.avcSpoofStatus) {
                                "unsupported" -> stringResource(id = R.string.feature_status_unsupported_summary)
                                "managed" -> stringResource(id = R.string.feature_status_managed_summary)
                                "forced" -> stringResource(id = R.string.feature_status_forced_summary)
                                else -> stringResource(id = R.string.settings_avc_spoof_summary)
                            }
                            CouixSwitchItem(
                                title = stringResource(id = R.string.settings_avc_spoof),
                                summary = avcSpoofSummary,
                                icon = Icons.Filled.Security,
                                checked = uiState.isAvcSpoofEnabled,
                                onCheckedChange = viewModel::setAvcSpoofEnabled,
                                enabled = uiState.avcSpoofStatus == "supported",
                            )
                        }
                        item {
                            val hideMountsSummary = when (uiState.hideMountsStatus) {
                                "unsupported" -> stringResource(id = R.string.feature_status_unsupported_summary)
                                "managed" -> stringResource(id = R.string.feature_status_managed_summary)
                                "forced" -> stringResource(id = R.string.feature_status_forced_summary)
                                else -> stringResource(id = R.string.settings_hide_mounts_summary)
                            }
                            CouixSwitchItem(
                                title = stringResource(id = R.string.settings_hide_mounts),
                                summary = hideMountsSummary,
                                icon = Icons.Filled.Security,
                                checked = uiState.isHideMountsEnabled,
                                onCheckedChange = viewModel::setHideMountsEnabled,
                                enabled = uiState.hideMountsStatus == "supported",
                            )
                        }
                        item {
                            val folkMount = uiState.folkMountStatus
                            CouixSwitchItem(
                                title = stringResource(id = R.string.settings_builtin_mount),
                                summary = stringResource(id = R.string.settings_builtin_mount_summary),
                                icon = Icons.Filled.Folder,
                                checked = folkMount?.isBuiltinSelected == true,
                                onCheckedChange = viewModel::setBuiltinMountEnabled,
                                enabled = folkMount != null && !uiState.isFolkMountWriting,
                            )
                        }
                        item {
                            CouixItem(
                                title = stringResource(id = R.string.settings_path_hide),
                                summary = stringResource(id = R.string.settings_path_hide_summary),
                                icon = Icons.Filled.FolderOff,
                                onClick = { navigator.push(Route.PathHide) },
                            )
                        }
                    }
                }
            }
            }
        }
    }
}
