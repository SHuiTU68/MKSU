package me.weishu.kernelsu.ui.component.couix

import androidx.compose.foundation.layout.size
import androidx.compose.material3.Icon
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.unit.dp
import me.weishu.kernelsu.ui.component.coui.SegmentedColumn
import me.weishu.kernelsu.ui.component.coui.SegmentedColumnScope
import me.weishu.kernelsu.ui.component.coui.SegmentedDropdownItem
import me.weishu.kernelsu.ui.component.coui.SegmentedListItem
import me.weishu.kernelsu.ui.component.coui.SegmentedSwitchItem

/**
 * COUIX — the unified component layer of the COUIX interface style.
 *
 * COUIX fuses the two component libraries used by the manager:
 *  - Miuix supplies the chrome: glass top app bar, blurred backdrop, iOS-style floating
 *    bottom bar and scroll haptics.
 *  - COUI supplies the content controls: segmented groups, list rows, switches, dropdowns.
 *
 * Pages should only use Couix* components so that the recipe lives in one place. The
 * Material (Material 3) style keeps its own screens untouched.
 */
typealias CouixGroupScope = SegmentedColumnScope

/** COUIX group: a rounded card holding segmented rows (COUI's SegmentedColumn). */
@Composable
fun CouixGroup(
    modifier: Modifier = Modifier,
    title: String = "",
    footer: String = "",
    content: CouixGroupScope.() -> Unit,
) {
    SegmentedColumn(modifier = modifier, title = title, footer = footer, content = content)
}

/** COUIX row: optional icon + title + value/summary, optionally clickable. */
@Composable
fun CouixItem(
    title: String,
    summary: String? = null,
    icon: ImageVector? = null,
    onClick: (() -> Unit)? = null,
) {
    SegmentedListItem(
        onClick = onClick,
        headlineContent = { Text(title) },
        supportingContent = summary?.let { { Text(it) } },
        leadingContent = icon?.let { { Icon(it, title, modifier = Modifier.size(24.dp)) } },
    )
}

/** COUIX switch row. */
@Composable
fun CouixSwitchItem(
    title: String,
    checked: Boolean,
    onCheckedChange: (Boolean) -> Unit,
    summary: String? = null,
    icon: ImageVector? = null,
    enabled: Boolean = true,
) {
    SegmentedSwitchItem(
        icon = icon,
        title = title,
        summary = summary,
        checked = checked,
        enabled = enabled,
        onCheckedChange = onCheckedChange,
    )
}

/** COUIX dropdown row. */
@Composable
fun CouixDropdownItem(
    title: String,
    items: List<String>,
    selectedIndex: Int,
    onItemSelected: (Int) -> Unit,
    summary: String? = null,
    icon: ImageVector? = null,
    enabled: Boolean = true,
) {
    SegmentedDropdownItem(
        icon = icon,
        title = title,
        summary = summary,
        items = items,
        enabled = enabled,
        selectedIndex = selectedIndex,
        onItemSelected = onItemSelected,
    )
}