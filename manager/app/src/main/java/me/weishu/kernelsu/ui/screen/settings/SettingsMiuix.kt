package me.weishu.kernelsu.ui.screen.settings

import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Modifier
import androidx.compose.ui.focus.focusRestorer
import androidx.compose.ui.input.nestedscroll.nestedScroll
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import me.weishu.kernelsu.R
import me.weishu.kernelsu.ui.UiMode
import me.weishu.kernelsu.ui.component.KsuIsValid
import me.weishu.kernelsu.ui.component.bottombar.LocalRailCenterObstructionStart
import me.weishu.kernelsu.ui.component.bottombar.LocalRailTitleAlpha
import me.weishu.kernelsu.ui.component.bottombar.miuixPageHorizontalInsets
import me.weishu.kernelsu.ui.component.bottombar.miuixPageTopBarInsets
import me.weishu.kernelsu.ui.component.coui.SegmentedColumn
import me.weishu.kernelsu.ui.component.coui.SegmentedDropdownItem
import me.weishu.kernelsu.ui.component.coui.SegmentedListItem
import me.weishu.kernelsu.ui.component.coui.SegmentedSwitchItem
import me.weishu.kernelsu.ui.component.dialog.rememberLoadingDialog
import me.weishu.kernelsu.ui.component.miuix.SendLogDialog
import me.weishu.kernelsu.ui.component.uninstalldialog.UninstallDialog
import me.weishu.kernelsu.ui.theme.LocalEnableBlur
import me.weishu.kernelsu.ui.util.overScrollTopAppBar
import me.weishu.kernelsu.ui.util.rememberBlurBackdrop
import me.weishu.kernelsu.ui.util.shouldShowSplitPane
import top.yukonga.miuix.kmp.basic.MiuixScrollBehavior
import top.yukonga.miuix.kmp.basic.Scaffold
import top.yukonga.miuix.kmp.blur.layerBackdrop
import top.yukonga.miuix.kmp.glass.GlassTopAppBar
import top.yukonga.miuix.kmp.utils.scrollEndHaptic
import androidx.compose.foundation.lazy.rememberLazyListState
import me.weishu.kernelsu.ui.component.couix.LingdongHost

/**
 * COUIX settings page: Miuix glass chrome (top bar / backdrop / floating bottom bar)
 * with COUI segmented-list components for every option group.
 *
 * @author weishu
 * @date 2023/1/1.
 */
@Composable
fun SettingPagerMiuix(
    uiState: SettingsUiState,
    actions: SettingsScreenActions,
    bottomInnerPadding: Dp,
) {
    val scrollBehavior = MiuixScrollBehavior()
    val enableBlur = LocalEnableBlur.current
    val backdrop = rememberBlurBackdrop(enableBlur)
    val loadingDialog = rememberLoadingDialog()
    val showUninstallDialog = rememberSaveable { mutableStateOf(false) }
    val showSendLogDialog = rememberSaveable { mutableStateOf(false) }

    Scaffold(
        topBar = {
            GlassTopAppBar(
                expandable = !shouldShowSplitPane(),
                titleAlpha = LocalRailTitleAlpha.current,
                centerObstructionStart = LocalRailCenterObstructionStart.current(),
                contentModifier = Modifier.miuixPageTopBarInsets(),
                defaultWindowInsetsPadding = false,
                backdrop = backdrop,
                progressiveBlur = true,
                title = stringResource(R.string.settings),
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
                    .focusRestorer()
                    .fillMaxHeight()
                    .scrollEndHaptic()
                    .overScrollTopAppBar(scrollBehavior)
                    .nestedScroll(scrollBehavior.nestedScrollConnection)
                    .padding(horizontal = 12.dp),
                contentPadding = innerPadding,
                overscrollEffect = null,
            ) {
                item {
                    SegmentedColumn(
                        modifier = Modifier
                            .padding(top = 12.dp)
                            .fillMaxWidth(),
                    ) {
                        item {
                            SegmentedSwitchItem(
                                title = stringResource(id = R.string.settings_check_update),
                                summary = stringResource(id = R.string.settings_check_update_summary),
                                checked = uiState.checkUpdate,
                                onCheckedChange = actions.onSetCheckUpdate
                            )
                        }
                        item {
                            KsuIsValid {
                                SegmentedSwitchItem(
                                    title = stringResource(id = R.string.settings_module_check_update),
                                    summary = stringResource(id = R.string.settings_check_update_summary),
                                    checked = uiState.checkModuleUpdate,
                                    onCheckedChange = actions.onSetCheckModuleUpdate
                                )
                            }
                        }
                    }

                    SegmentedColumn(
                        modifier = Modifier
                            .padding(top = 12.dp)
                            .fillMaxWidth(),
                    ) {
                        item {
                            SegmentedDropdownItem(
                                title = stringResource(id = R.string.settings_ui_mode),
                                summary = stringResource(id = R.string.settings_ui_mode_summary),
                                items = UiMode.entries.map { it.label },
                                selectedIndex = if (uiState.uiMode == UiMode.Material.value) 1 else 0,
                                onItemSelected = actions.onSetUiModeIndex
                            )
                        }
                        item {
                            SegmentedListItem(
                                onClick = actions.onOpenTheme,
                                headlineContent = { Text(stringResource(id = R.string.settings_theme)) },
                                supportingContent = { Text(stringResource(id = R.string.settings_theme_summary)) },
                            )
                        }
                        item {
                            SegmentedListItem(
                                onClick = actions.onOpenFeatureSettings,
                                headlineContent = { Text(stringResource(id = R.string.settings_features)) },
                                supportingContent = { Text(stringResource(id = R.string.settings_features_summary)) },
                            )
                        }
                    }

                    KsuIsValid {
                        SegmentedColumn(
                            modifier = Modifier
                                .padding(top = 12.dp)
                                .fillMaxWidth(),
                        ) {
                            item {
                                SegmentedListItem(
                                    onClick = actions.onOpenProfileTemplate,
                                    headlineContent = { Text(stringResource(id = R.string.settings_profile_template)) },
                                    supportingContent = { Text(stringResource(id = R.string.settings_profile_template_summary)) },
                                )
                            }
                        }
                    }

                    KsuIsValid {
                        SegmentedColumn(
                            modifier = Modifier
                                .padding(top = 12.dp)
                                .fillMaxWidth(),
                        ) {
                            item {
                                val suCompatModeItems = listOf(
                                    stringResource(id = R.string.settings_mode_enable_by_default),
                                    stringResource(id = R.string.settings_mode_disable_until_reboot),
                                    stringResource(id = R.string.settings_mode_disable_always),
                                )
                                val suSummary = when (uiState.suCompatStatus) {
                                    "unsupported" -> stringResource(id = R.string.feature_status_unsupported_summary)
                                    "managed" -> stringResource(id = R.string.feature_status_managed_summary)
                                    "forced" -> stringResource(id = R.string.feature_status_forced_summary)
                                    else -> stringResource(id = R.string.settings_sucompat_summary)
                                }
                                SegmentedDropdownItem(
                                    title = stringResource(id = R.string.settings_sucompat),
                                    summary = suSummary,
                                    items = suCompatModeItems,
                                    enabled = uiState.suCompatStatus == "supported",
                                    selectedIndex = uiState.suCompatMode,
                                    onItemSelected = actions.onSetSuCompatMode
                                )
                            }
                            item {
                                val umountSummary = when (uiState.kernelUmountStatus) {
                                    "unsupported" -> stringResource(id = R.string.feature_status_unsupported_summary)
                                    "managed" -> stringResource(id = R.string.feature_status_managed_summary)
                                    "forced" -> stringResource(id = R.string.feature_status_forced_summary)
                                    else -> stringResource(id = R.string.settings_kernel_umount_summary)
                                }
                                SegmentedSwitchItem(
                                    title = stringResource(id = R.string.settings_kernel_umount),
                                    summary = umountSummary,
                                    enabled = uiState.kernelUmountStatus == "supported",
                                    checked = uiState.isKernelUmountEnabled,
                                    onCheckedChange = actions.onSetKernelUmountEnabled
                                )
                            }
                            item {
                                val sulogSummary = when (uiState.sulogStatus) {
                                    "unsupported" -> stringResource(id = R.string.feature_status_unsupported_summary)
                                    "managed" -> stringResource(id = R.string.feature_status_managed_summary)
                                    "forced" -> stringResource(id = R.string.feature_status_forced_summary)
                                    else -> stringResource(id = R.string.settings_sulog_summary)
                                }
                                SegmentedSwitchItem(
                                    title = stringResource(id = R.string.settings_sulog),
                                    summary = sulogSummary,
                                    enabled = uiState.sulogStatus == "supported",
                                    checked = uiState.isSulogEnabled,
                                    onCheckedChange = actions.onSetSulogEnabled
                                )
                            }
                            item {
                                val adbRootSummary = when (uiState.adbRootStatus) {
                                    "unsupported" -> stringResource(id = R.string.feature_status_unsupported_summary)
                                    "managed" -> stringResource(id = R.string.feature_status_managed_summary)
                                    "forced" -> stringResource(id = R.string.feature_status_forced_summary)
                                    else -> stringResource(id = R.string.settings_adb_root_summary)
                                }
                                SegmentedSwitchItem(
                                    title = stringResource(id = R.string.settings_adb_root),
                                    summary = adbRootSummary,
                                    enabled = uiState.adbRootStatus == "supported",
                                    checked = uiState.isAdbRootEnabled,
                                    onCheckedChange = actions.onSetAdbRootEnabled
                                )
                            }
                            item {
                                val shellSuAdbOnlySummary = when (uiState.shellSuAdbOnlyStatus) {
                                    "unsupported" -> stringResource(id = R.string.feature_status_unsupported_summary)
                                    "managed" -> stringResource(id = R.string.feature_status_managed_summary)
                                    "forced" -> stringResource(id = R.string.feature_status_forced_summary)
                                    else -> stringResource(id = R.string.settings_shell_su_adb_only_summary)
                                }
                                SegmentedSwitchItem(
                                    title = stringResource(id = R.string.settings_shell_su_adb_only),
                                    summary = shellSuAdbOnlySummary,
                                    enabled = uiState.shellSuAdbOnlyStatus == "supported",
                                    checked = uiState.isShellSuAdbOnlyEnabled,
                                    onCheckedChange = actions.onSetShellSuAdbOnlyEnabled
                                )
                            }
                            item {
                                SegmentedSwitchItem(
                                    title = stringResource(id = R.string.settings_soft_reboot),
                                    summary = stringResource(id = R.string.settings_soft_reboot_summary),
                                    enabled = !uiState.isLateLoadMode,
                                    checked = uiState.isLateLoadMode || uiState.useSoftReboot,
                                    onCheckedChange = actions.onSetUseSoftReboot
                                )
                            }
                        }

                        SegmentedColumn(
                            modifier = Modifier
                                .padding(top = 12.dp)
                                .fillMaxWidth(),
                        ) {
                            item {
                                SegmentedSwitchItem(
                                    title = stringResource(id = R.string.settings_umount_modules_default),
                                    summary = stringResource(id = R.string.settings_umount_modules_default_summary),
                                    checked = uiState.isDefaultUmountModules,
                                    onCheckedChange = actions.onSetDefaultUmountModules
                                )
                            }
                            item {
                                SegmentedSwitchItem(
                                    title = stringResource(id = R.string.enable_web_debugging),
                                    summary = stringResource(id = R.string.enable_web_debugging_summary),
                                    checked = uiState.enableWebDebugging,
                                    onCheckedChange = actions.onSetEnableWebDebugging
                                )
                            }
                            item {
                                SegmentedSwitchItem(
                                    title = stringResource(id = R.string.settings_auto_jailbreak),
                                    summary = stringResource(id = R.string.settings_auto_jailbreak_summary),
                                    enabled = uiState.isLateLoadMode,
                                    checked = uiState.autoJailbreak,
                                    onCheckedChange = actions.onSetAutoJailbreak
                                )
                            }
                        }
                    }

                    if (uiState.isLkmMode) {
                        SegmentedColumn(
                            modifier = Modifier
                                .padding(top = 12.dp)
                                .fillMaxWidth(),
                        ) {
                            item {
                                SegmentedListItem(
                                    onClick = { showUninstallDialog.value = true },
                                    enabled = !uiState.isLateLoadMode,
                                    headlineContent = { Text(stringResource(id = R.string.settings_uninstall)) },
                                )
                            }
                        }
                    }

                    SegmentedColumn(
                        modifier = Modifier
                            .padding(vertical = 12.dp)
                            .fillMaxWidth(),
                    ) {
                        item {
                            SegmentedListItem(
                                onClick = { showSendLogDialog.value = true },
                                headlineContent = { Text(stringResource(id = R.string.send_log)) },
                            )
                        }
                        item {
                            SegmentedListItem(
                                onClick = actions.onOpenAbout,
                                headlineContent = { Text(stringResource(id = R.string.about)) },
                            )
                        }
                    }
                    Spacer(Modifier.height(bottomInnerPadding))

                    UninstallDialog(
                        show = showUninstallDialog.value,
                        onDismissRequest = { showUninstallDialog.value = false }
                    )
                    SendLogDialog(
                        show = showSendLogDialog.value,
                        onDismissRequest = { showSendLogDialog.value = false },
                        loadingDialog = loadingDialog
                    )
                }
            }
            }
        }
    }
}
