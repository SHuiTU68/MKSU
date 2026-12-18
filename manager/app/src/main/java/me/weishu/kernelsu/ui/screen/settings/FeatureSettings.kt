package me.weishu.kernelsu.ui.screen.settings

import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.WindowInsetsSides
import androidx.compose.foundation.layout.only
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawing
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Security
import androidx.compose.material.icons.filled.Sync
import androidx.compose.material3.Icon
import androidx.compose.material3.LargeFlexibleTopAppBar
import androidx.compose.material3.Text
import androidx.compose.material3.TopAppBarDefaults
import androidx.compose.material3.rememberTopAppBarState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.platform.LocalContext
import kotlinx.coroutines.launch
import androidx.compose.ui.Modifier
import androidx.compose.ui.input.nestedscroll.nestedScroll
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import androidx.lifecycle.viewmodel.compose.viewModel
import me.weishu.kernelsu.R
import me.weishu.kernelsu.ui.LocalUiMode
import me.weishu.kernelsu.ui.UiMode
import me.weishu.kernelsu.ui.component.material.ExpressiveScaffold
import me.weishu.kernelsu.ui.component.material.SegmentedColumn
import me.weishu.kernelsu.ui.component.material.SegmentedSwitchItem
import me.weishu.kernelsu.ui.component.material.TopBarBackButton
import me.weishu.kernelsu.ui.component.material.expressiveTopAppBarColors
import me.weishu.kernelsu.ui.navigation3.LocalNavigator
import me.weishu.kernelsu.ui.viewmodel.SettingsViewModel

@Composable
fun FeatureSettingsScreen() {
    when (LocalUiMode.current) {
        UiMode.Miuix -> FeatureSettingsMiuixScreen()
        UiMode.Material -> FeatureSettingsMaterialScreen()
    }
}

@Composable
private fun FeatureSettingsMaterialScreen() {
    val navigator = LocalNavigator.current
    val viewModel = viewModel<SettingsViewModel>()
    val uiState by viewModel.uiState.collectAsStateWithLifecycle()
    val scrollBehavior = TopAppBarDefaults.exitUntilCollapsedScrollBehavior(rememberTopAppBarState())

    ExpressiveScaffold(
        topBar = {
            LargeFlexibleTopAppBar(
                title = { Text(stringResource(R.string.settings_features)) },
                colors = expressiveTopAppBarColors(),
                windowInsets = WindowInsets.safeDrawing.only(WindowInsetsSides.Top + WindowInsetsSides.Horizontal),
                navigationIcon = { TopBarBackButton(onClick = { navigator.pop() }) },
                scrollBehavior = scrollBehavior
            )
        },
        contentWindowInsets = WindowInsets.safeDrawing.only(WindowInsetsSides.Top + WindowInsetsSides.Horizontal)
    ) { paddingValues ->
        Column(
            modifier = Modifier
                .padding(paddingValues)
                .nestedScroll(scrollBehavior.nestedScrollConnection)
                .verticalScroll(rememberScrollState())
        ) {
            SegmentedColumn(
                modifier = Modifier.padding(start = 16.dp, end = 16.dp, top = 8.dp, bottom = 13.dp),
                content = listOf(
                    {
                        val selinuxHideSummary = when (uiState.selinuxHideStatus) {
                            "unsupported" -> stringResource(id = R.string.feature_status_unsupported_summary)
                            "managed" -> stringResource(id = R.string.feature_status_managed_summary)
                            "forced" -> stringResource(id = R.string.feature_status_forced_summary)
                            else -> stringResource(id = R.string.settings_selinux_hide_summary)
                        }
                        SegmentedSwitchItem(
                            icon = Icons.Filled.Security,
                            title = stringResource(id = R.string.settings_selinux_hide),
                            summary = selinuxHideSummary,
                            enabled = uiState.selinuxHideStatus == "supported",
                            checked = uiState.isSelinuxHideEnabled,
                            onCheckedChange = viewModel::setSelinuxHideEnabled
                        )
                    },
                    {
                        val avcSpoofSummary = when (uiState.avcSpoofStatus) {
                            "unsupported" -> stringResource(id = R.string.feature_status_unsupported_summary)
                            "managed" -> stringResource(id = R.string.feature_status_managed_summary)
                            "forced" -> stringResource(id = R.string.feature_status_forced_summary)
                            else -> stringResource(id = R.string.settings_avc_spoof_summary)
                        }
                        SegmentedSwitchItem(
                            icon = Icons.Filled.Security,
                            title = stringResource(id = R.string.settings_avc_spoof),
                            summary = avcSpoofSummary,
                            enabled = uiState.avcSpoofStatus == "supported",
                            checked = uiState.isAvcSpoofEnabled,
                            onCheckedChange = viewModel::setAvcSpoofEnabled
                        )
                    },
                    {
                        val hideMountsSummary = when (uiState.hideMountsStatus) {
                            "unsupported" -> stringResource(id = R.string.feature_status_unsupported_summary)
                            "managed" -> stringResource(id = R.string.feature_status_managed_summary)
                            "forced" -> stringResource(id = R.string.feature_status_forced_summary)
                            else -> stringResource(id = R.string.settings_hide_mounts_summary)
                        }
                        SegmentedSwitchItem(
                            icon = Icons.Filled.Security,
                            title = stringResource(id = R.string.settings_hide_mounts),
                            summary = hideMountsSummary,
                            enabled = uiState.hideMountsStatus == "supported",
                            checked = uiState.isHideMountsEnabled,
                            onCheckedChange = viewModel::setHideMountsEnabled
                        )
                    },
                    {
                        val context = LocalContext.current
                        val scope = rememberCoroutineScope()
                        var dynEnabled by remember { mutableStateOf<Boolean?>(null) }
                        LaunchedEffect(Unit) { dynEnabled = isDynamicManagerConfigured() }
                        SegmentedSwitchItem(
                            icon = Icons.Filled.Sync,
                            title = stringResource(id = R.string.dynamic_manager),
                            summary = if (dynEnabled == true) {
                                stringResource(id = R.string.dynamic_manager_enabled_summary)
                            } else {
                                stringResource(id = R.string.dynamic_manager_summary)
                            },
                            enabled = true,
                            checked = dynEnabled == true,
                            onCheckedChange = { checked ->
                                dynEnabled = checked
                                scope.launch {
                                    setDynamicManagerEnabled(context, checked)
                                    dynEnabled = isDynamicManagerConfigured()
                                }
                            }
                        )
                    }
                )
            )
        }
    }
}
