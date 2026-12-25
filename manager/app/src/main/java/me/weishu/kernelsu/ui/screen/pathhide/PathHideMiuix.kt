package me.weishu.kernelsu.ui.screen.pathhide

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.text.input.TextFieldLineLimits
import androidx.compose.foundation.text.input.TextFieldState
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.rounded.PlaylistAdd
import androidx.compose.material.icons.filled.Add
import androidx.compose.material.icons.filled.DeleteSweep
import androidx.compose.material.icons.filled.FolderOff
import androidx.compose.material.icons.filled.Info
import androidx.compose.material.icons.filled.Refresh
import androidx.compose.material.icons.filled.Warning
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.input.nestedscroll.nestedScroll
import androidx.compose.ui.platform.LocalLayoutDirection
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.unit.LayoutDirection
import androidx.compose.ui.unit.dp
import me.weishu.kernelsu.R
import me.weishu.kernelsu.data.pathhide.PATH_HIDE_MAX_PATHS
import me.weishu.kernelsu.data.pathhide.PathHideInputError
import me.weishu.kernelsu.data.pathhide.PathHideInputs
import me.weishu.kernelsu.data.pathhide.PathHideStatus
import me.weishu.kernelsu.ui.component.bottombar.miuixPageHorizontalInsets
import me.weishu.kernelsu.ui.component.coui.ManagerActionButton
import me.weishu.kernelsu.ui.component.coui.SegmentedColumn
import me.weishu.kernelsu.ui.component.coui.SegmentedListItem
import me.weishu.kernelsu.ui.component.coui.SegmentedSwitchItem
import me.weishu.kernelsu.ui.component.couix.LingdongHost
import me.weishu.kernelsu.ui.navigation3.LocalNavigator
import me.weishu.kernelsu.ui.theme.LocalEnableBlur
import me.weishu.kernelsu.ui.util.LocalPageBackdrop
import me.weishu.kernelsu.ui.util.overScrollTopAppBar
import me.weishu.kernelsu.ui.util.rememberBlurBackdrop
import me.weishu.kernelsu.ui.util.shouldShowSplitPane
import me.weishu.kernelsu.ui.viewmodel.PathHideUiState
import me.weishu.kernelsu.ui.viewmodel.PathHideViewModel
import top.yukonga.miuix.kmp.basic.Icon
import top.yukonga.miuix.kmp.basic.MiuixScrollBehavior
import top.yukonga.miuix.kmp.basic.Scaffold
import top.yukonga.miuix.kmp.basic.SnackbarHost
import top.yukonga.miuix.kmp.basic.SnackbarHostState
import top.yukonga.miuix.kmp.basic.Text as MiuixText
import top.yukonga.miuix.kmp.blur.layerBackdrop
import top.yukonga.miuix.kmp.glass.GlassDialog
import top.yukonga.miuix.kmp.glass.GlassDialogButton
import top.yukonga.miuix.kmp.glass.GlassDialogButtonRole
import top.yukonga.miuix.kmp.glass.GlassIconButton
import top.yukonga.miuix.kmp.glass.GlassTextField
import top.yukonga.miuix.kmp.glass.GlassTopAppBar
import top.yukonga.miuix.kmp.icon.MiuixIcons
import top.yukonga.miuix.kmp.icon.symbol.ChevronBackward
import top.yukonga.miuix.kmp.symbol.toImageVector
import top.yukonga.miuix.kmp.theme.MiuixTheme
import top.yukonga.miuix.kmp.theme.MiuixTheme.colorScheme
import top.yukonga.miuix.kmp.utils.scrollEndHaptic

@Composable
internal fun PathHideMiuix(state: PathHideUiState, viewModel: PathHideViewModel) {
    val navigator = LocalNavigator.current
    val snackbar = remember { SnackbarHostState() }
    val scrollBehavior = MiuixScrollBehavior()
    val enableBlurState = LocalEnableBlur.current
    val backdrop = rememberBlurBackdrop(enableBlurState)
    var showAdd by rememberSaveable { mutableStateOf(false) }
    var showBatch by rememberSaveable { mutableStateOf(false) }
    var editingPath by rememberSaveable { mutableStateOf<String?>(null) }
    var deletingPath by rememberSaveable { mutableStateOf<String?>(null) }
    var confirmClear by rememberSaveable { mutableStateOf(false) }
    val status = state.status
    val canEdit = state.hasLoaded && status.supported && !state.busy
    val canClear = !state.busy && (
        status.configured || status.saved.paths.isNotEmpty() || status.kernel.enabled ||
            status.pendingReboot || status.configError != null || status.kernelError != null ||
            status.errors.isNotEmpty()
        )

    LaunchedEffect(state.message) {
        state.message?.let {
            snackbar.showSnackbar(it)
            viewModel.clearMessage()
        }
    }

    if (showAdd) {
        PathDialogMiuix(
            original = null,
            existing = status.saved.paths,
            onDismiss = { showAdd = false },
            onSave = {
                showAdd = false
                viewModel.addPaths(listOf(it))
            },
        )
    }
    editingPath?.let { original ->
        PathDialogMiuix(
            original = original,
            existing = status.saved.paths,
            onDismiss = { editingPath = null },
            onSave = {
                editingPath = null
                viewModel.replacePath(original, it)
            },
        )
    }
    if (showBatch) {
        BatchPathDialogMiuix(
            existing = status.saved.paths,
            onDismiss = { showBatch = false },
            onAdd = {
                showBatch = false
                viewModel.addPaths(it)
            },
        )
    }
    deletingPath?.let { path ->
        ConfirmDialogMiuix(
            title = stringResource(R.string.path_hide_remove_title),
            onDismiss = { deletingPath = null },
            confirmText = stringResource(R.string.path_hide_remove),
            confirmEnabled = canEdit,
            onConfirm = {
                deletingPath = null
                viewModel.removePath(path)
            },
            content = {
                Column {
                    Text(text = path, fontFamily = FontFamily.Monospace)
                    Spacer(Modifier.height(8.dp))
                    MiuixText(text = stringResource(R.string.path_hide_remove_confirm))
                }
            },
        )
    }
    if (confirmClear) {
        ConfirmDialogMiuix(
            title = stringResource(R.string.path_hide_clear),
            onDismiss = { confirmClear = false },
            confirmText = stringResource(R.string.path_hide_clear),
            onConfirm = {
                confirmClear = false
                viewModel.clear()
            },
            content = {
                MiuixText(text = stringResource(R.string.path_hide_clear_confirm))
            },
        )
    }

    Scaffold(
        topBar = {
            GlassTopAppBar(
                backdrop = backdrop,
                progressiveBlur = true,
                expandable = !shouldShowSplitPane(),
                title = stringResource(R.string.path_hide_title),
                navigationIcon = {
                    GlassIconButton(onClick = { navigator.pop() }) {
                        val layoutDirection = LocalLayoutDirection.current
                        Icon(
                            modifier = Modifier.size(28.dp).graphicsLayer {
                                if (layoutDirection == LayoutDirection.Rtl) scaleX = -1f
                            },
                            imageVector = MiuixIcons.Symbol.ChevronBackward.toImageVector(),
                            contentDescription = null,
                            tint = colorScheme.onBackground,
                        )
                    }
                },
                actions = {
                    GlassIconButton(onClick = viewModel::refresh) {
                        Icon(
                            modifier = Modifier.size(24.dp),
                            imageVector = Icons.Filled.Refresh,
                            contentDescription = null,
                            tint = colorScheme.onSurfaceVariantActions,
                        )
                    }
                },
                scrollBehavior = scrollBehavior,
            )
        },
        popupHost = { },
        snackbarHost = {
            SnackbarHost(
                state = snackbar,
                modifier = Modifier.padding(bottom = 20.dp),
            )
        },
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
                        Column(modifier = Modifier.padding(top = 8.dp)) {
                            if (state.loading && !state.hasLoaded) {
                                Text(
                                    text = stringResource(R.string.path_hide_loading),
                                    style = MaterialTheme.typography.bodyMedium,
                                    color = colorScheme.onSurfaceVariantActions,
                                    modifier = Modifier.padding(horizontal = 16.dp, vertical = 8.dp),
                                )
                            }
                            SegmentedColumn(
                                modifier = Modifier
                                    .fillMaxWidth()
                                    .padding(top = 4.dp, start = 4.dp, end = 4.dp),
                            ) {
                                item {
                                    SegmentedSwitchItem(
                                        icon = Icons.Filled.FolderOff,
                                        title = stringResource(R.string.path_hide_enable),
                                        summary = enableSummary(status),
                                        checked = status.saved.enabled,
                                        enabled = canEdit && (!status.susfsBlocked || status.saved.enabled),
                                        onCheckedChange = viewModel::setEnabled,
                                    )
                                }
                                item {
                                    SegmentedListItem(
                                        headlineContent = { Text(stringResource(R.string.path_hide_backend)) },
                                        supportingContent = { Text(stringResource(R.string.path_hide_backend_summary)) },
                                        leadingContent = { Icon(Icons.Filled.Info, null) },
                                    )
                                }
                                item {
                                    SegmentedListItem(
                                        headlineContent = { Text(stringResource(R.string.path_hide_kernel_state)) },
                                        supportingContent = { Text(kernelStateSummary(status)) },
                                        leadingContent = { Icon(Icons.Filled.Info, null) },
                                    )
                                }
                                item(visible = status.pendingReboot) {
                                    SegmentedListItem(
                                        headlineContent = { Text(stringResource(R.string.path_hide_pending_reboot)) },
                                        leadingContent = { Icon(Icons.Filled.Warning, null) },
                                    )
                                }
                            }

                            errorLines(status).takeIf { it.isNotEmpty() }?.let { lines ->
                                Text(
                                    text = lines.joinToString("\n"),
                                    color = MaterialTheme.colorScheme.error,
                                    style = MaterialTheme.typography.bodySmall,
                                    modifier = Modifier.padding(horizontal = 16.dp, vertical = 8.dp),
                                )
                            }

                            Spacer(Modifier.height(16.dp))
                            SegmentedColumn(
                                modifier = Modifier
                                    .fillMaxWidth()
                                    .padding(start = 4.dp, end = 4.dp),
                                title = stringResource(
                                    R.string.path_hide_saved_paths,
                                    status.saved.paths.size,
                                    PATH_HIDE_MAX_PATHS,
                                ),
                            ) {
                                item {
                                    SegmentedListItem(
                                        headlineContent = { Text(stringResource(R.string.path_hide_add)) },
                                        supportingContent = { Text(stringResource(R.string.path_hide_add_summary)) },
                                        leadingContent = { Icon(Icons.Filled.Add, null) },
                                        enabled = canEdit,
                                        onClick = { showAdd = true },
                                    )
                                }
                                item {
                                    SegmentedListItem(
                                        headlineContent = { Text(stringResource(R.string.path_hide_batch_add)) },
                                        supportingContent = { Text(stringResource(R.string.path_hide_batch_add_summary)) },
                                        leadingContent = { Icon(Icons.AutoMirrored.Rounded.PlaylistAdd, null) },
                                        enabled = canEdit,
                                        onClick = { showBatch = true },
                                    )
                                }
                                if (status.saved.paths.isEmpty()) {
                                    item {
                                        SegmentedListItem(
                                            headlineContent = { Text(stringResource(R.string.path_hide_no_paths)) },
                                            leadingContent = { Icon(Icons.Filled.FolderOff, null) },
                                            enabled = false,
                                        )
                                    }
                                } else {
                                    status.saved.paths.forEach { path ->
                                        item(key = path) {
                                            SegmentedListItem(
                                                headlineContent = { Text(path) },
                                                leadingContent = { Icon(Icons.Filled.FolderOff, null) },
                                                trailingContent = {
                                                    ManagerActionButton(
                                                        onClick = { deletingPath = path },
                                                        enabled = canEdit,
                                                    ) {
                                                        Text(stringResource(R.string.path_hide_remove))
                                                    }
                                                },
                                                enabled = canEdit,
                                                onClick = { editingPath = path },
                                            )
                                        }
                                    }
                                }
                            }

                            Spacer(Modifier.height(16.dp))
                            SegmentedColumn(
                                modifier = Modifier
                                    .fillMaxWidth()
                                    .padding(start = 4.dp, end = 4.dp),
                            ) {
                                item(visible = status.configured) {
                                    SegmentedListItem(
                                        headlineContent = { Text(stringResource(R.string.path_hide_apply_saved)) },
                                        supportingContent = { Text(stringResource(R.string.path_hide_apply_saved_summary)) },
                                        leadingContent = { Icon(Icons.Filled.Refresh, null) },
                                        enabled = canEdit && !status.susfsBlocked,
                                        onClick = viewModel::apply,
                                    )
                                }
                                item(visible = canClear) {
                                    SegmentedListItem(
                                        headlineContent = { Text(stringResource(R.string.path_hide_clear)) },
                                        supportingContent = { Text(stringResource(R.string.path_hide_clear_summary)) },
                                        leadingContent = { Icon(Icons.Filled.DeleteSweep, null) },
                                        enabled = canClear,
                                        onClick = { confirmClear = true },
                                    )
                                }
                            }

                            val compatNote = if (status.supported && !status.compatSupported) {
                                stringResource(R.string.path_hide_compat_note)
                            } else {
                                null
                            }
                            Text(
                                text = listOfNotNull(
                                    stringResource(R.string.path_hide_visibility_note),
                                    stringResource(R.string.path_hide_scope_note, stringResource(R.string.profile_umount_modules)),
                                    stringResource(R.string.path_hide_version_note),
                                    compatNote,
                                ).joinToString("\n\n"),
                                style = MaterialTheme.typography.bodySmall,
                                color = colorScheme.onSurfaceVariantActions,
                                modifier = Modifier.padding(horizontal = 16.dp, vertical = 12.dp),
                            )
                            Spacer(Modifier.height(16.dp))
                        }
                    }
                }
            }
        }
    }
}

@Composable
private fun ConfirmDialogMiuix(
    title: String,
    onDismiss: () -> Unit,
    confirmText: String,
    onConfirm: () -> Unit,
    confirmEnabled: Boolean = true,
    content: @Composable () -> Unit,
) {
    GlassDialog(
        backdrop = LocalPageBackdrop.current,
        show = true,
        title = title,
        onDismissRequest = onDismiss,
        content = {
            Column {
                content()
                Spacer(Modifier.height(16.dp))
                Row(horizontalArrangement = Arrangement.SpaceBetween) {
                    GlassDialogButton(
                        onClick = onDismiss,
                        modifier = Modifier.weight(1f),
                    ) {
                        MiuixText(stringResource(android.R.string.cancel), style = MiuixTheme.textStyles.button)
                    }
                    Spacer(Modifier.width(20.dp))
                    GlassDialogButton(
                        onClick = onConfirm,
                        enabled = confirmEnabled,
                        modifier = Modifier.weight(1f),
                        role = GlassDialogButtonRole.Primary,
                    ) {
                        MiuixText(confirmText, style = MiuixTheme.textStyles.button)
                    }
                }
            }
        },
    )
}

@Composable
private fun PathDialogMiuix(
    original: String?,
    existing: List<String>,
    onDismiss: () -> Unit,
    onSave: (String) -> Unit,
) {
    val field = remember(original) { TextFieldState(original.orEmpty()) }
    val path = field.text.toString()
    val invalid = path.isNotEmpty() && !PathHideInputs.validPath(path)
    val duplicate = path != original && path in existing
    val valid = PathHideInputs.validPath(path) && !duplicate
    GlassDialog(
        backdrop = LocalPageBackdrop.current,
        show = true,
        title = stringResource(
            if (original == null) R.string.path_hide_add_title else R.string.path_hide_edit_title,
        ),
        onDismissRequest = onDismiss,
        content = {
            Column {
                GlassTextField(
                    state = field,
                    modifier = Modifier.fillMaxWidth().padding(bottom = 8.dp),
                    label = stringResource(R.string.path_hide_path_label),
                    lineLimits = TextFieldLineLimits.SingleLine,
                )
                when {
                    duplicate -> Text(
                        stringResource(R.string.path_hide_path_exists),
                        color = MaterialTheme.colorScheme.error,
                        style = MaterialTheme.typography.bodySmall,
                    )
                    invalid -> Text(
                        stringResource(R.string.path_hide_path_invalid),
                        color = MaterialTheme.colorScheme.error,
                        style = MaterialTheme.typography.bodySmall,
                    )
                    else -> Text(
                        stringResource(R.string.path_hide_scope_note, stringResource(R.string.profile_umount_modules)),
                        style = MaterialTheme.typography.bodySmall,
                        color = colorScheme.onSurfaceVariantActions,
                    )
                }
                Spacer(Modifier.height(16.dp))
                Row(horizontalArrangement = Arrangement.SpaceBetween) {
                    GlassDialogButton(
                        onClick = onDismiss,
                        modifier = Modifier.weight(1f),
                    ) {
                        MiuixText(stringResource(android.R.string.cancel), style = MiuixTheme.textStyles.button)
                    }
                    Spacer(Modifier.width(20.dp))
                    GlassDialogButton(
                        onClick = { onSave(path) },
                        enabled = valid,
                        modifier = Modifier.weight(1f),
                        role = GlassDialogButtonRole.Primary,
                    ) {
                        MiuixText(stringResource(R.string.path_hide_save), style = MiuixTheme.textStyles.button)
                    }
                }
            }
        },
    )
}

@Composable
private fun BatchPathDialogMiuix(
    existing: List<String>,
    onDismiss: () -> Unit,
    onAdd: (List<String>) -> Unit,
) {
    val field = remember { TextFieldState() }
    val text = field.text.toString()
    val parsed = remember(text) { runCatching { PathHideInputs.batchPaths(text) } }
    val merged = remember(parsed, existing) { parsed.mapCatching { PathHideInputs.addPaths(existing, it) } }
    val valid = parsed.isSuccess && merged.isSuccess
    val error = merged.exceptionOrNull().takeUnless { text.isBlank() }?.let {
        stringResource((it as? PathHideInputError)?.messageRes ?: R.string.path_hide_invalid_path)
    }
    GlassDialog(
        backdrop = LocalPageBackdrop.current,
        show = true,
        title = stringResource(R.string.path_hide_batch_title),
        onDismissRequest = onDismiss,
        content = {
            Column {
                GlassTextField(
                    state = field,
                    modifier = Modifier.fillMaxWidth().heightIn(min = 120.dp).padding(bottom = 8.dp),
                    label = stringResource(R.string.path_hide_batch_label),
                    lineLimits = TextFieldLineLimits.MultiLine(maxHeightInLines = 8),
                )
                when {
                    error != null -> Text(
                        stringResource(R.string.path_hide_batch_invalid, error),
                        color = MaterialTheme.colorScheme.error,
                        style = MaterialTheme.typography.bodySmall,
                    )
                    parsed.isSuccess -> Text(
                        stringResource(R.string.path_hide_batch_count, parsed.getOrThrow().size),
                        style = MaterialTheme.typography.bodySmall,
                    )
                }
                Text(
                    stringResource(R.string.path_hide_batch_hint),
                    style = MaterialTheme.typography.bodySmall,
                    color = colorScheme.onSurfaceVariantActions,
                )
                Spacer(Modifier.height(16.dp))
                Row(horizontalArrangement = Arrangement.SpaceBetween) {
                    GlassDialogButton(
                        onClick = onDismiss,
                        modifier = Modifier.weight(1f),
                    ) {
                        MiuixText(stringResource(android.R.string.cancel), style = MiuixTheme.textStyles.button)
                    }
                    Spacer(Modifier.width(20.dp))
                    GlassDialogButton(
                        onClick = { onAdd(parsed.getOrThrow()) },
                        enabled = valid,
                        modifier = Modifier.weight(1f),
                        role = GlassDialogButtonRole.Primary,
                    ) {
                        MiuixText(stringResource(R.string.path_hide_save), style = MiuixTheme.textStyles.button)
                    }
                }
            }
        },
    )
}
