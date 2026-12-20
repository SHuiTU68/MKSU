package me.weishu.kernelsu.ui.component.couix

import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.lazy.LazyListState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.Stable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.runtime.snapshotFlow
import androidx.compose.runtime.staticCompositionLocalOf
import androidx.compose.runtime.withFrameNanos
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.layout.onGloballyPositioned
import androidx.compose.ui.layout.positionInWindow
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.unit.dp
import com.itos.coui.layout.CouiPageDefaults
import com.itos.coui.theme.CouiTheme
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.isActive
import me.weishu.kernelsu.ui.theme.LocalEnableLingdongContinuation
import kotlin.math.abs
import kotlin.math.exp

/**
 * "Lingdong continuation" scroll taper (COUIX).
 *
 * While a list is being scrolled, rows taper horizontally: the rows at the edge the content is
 * leaving keep their full width, rows further along the flow shrink towards their center. The
 * taper is driven by scroll speed and springs back to normal once the scroll settles.
 */
@Stable
internal class LingdongState {
    var energy by mutableFloatStateOf(0f)
    var direction by mutableFloatStateOf(1f)
    var viewportTop by mutableFloatStateOf(0f)
    var viewportBottom by mutableFloatStateOf(0f)
}

private class LingdongLocation {
    var centerY: Float = 0f
    var height: Float = 1f
}

internal val LocalLingdongState = staticCompositionLocalOf<LingdongState?> { null }

private const val MAX_TAPER = 0.88f
private const val MIN_SCALE = 0.05f
private const val RISE_TAU_SECONDS = 0.06f
private const val FALL_TAU_SECONDS = 0.18f

/** How quickly the taper follows a reversal of the scroll direction. */
private const val DIRECTION_TAU_SECONDS = 0.10f

/** Rows taller than this taper proportionally less, so big cards are not crushed. */
private const val ROW_REFERENCE_HEIGHT_DP = 64f
private const val MIN_HEIGHT_FACTOR = 0.3f

/** Scroll speed (dp/s) at which the taper reaches its maximum. */
private const val FULL_TAPER_SPEED_DP_PER_SECOND = 2600f

private fun scrollPosition(listState: LazyListState): Float {
    val info = listState.layoutInfo
    val visible = info.visibleItemsInfo
    val averageSize = if (visible.isEmpty()) {
        1f
    } else {
        visible.sumOf { it.size }.toFloat() / visible.size
    }
    return listState.firstVisibleItemIndex * averageSize + listState.firstVisibleItemScrollOffset
}

/**
 * Hosts the [LingdongRow] children of one screen-level list. Renders its content untouched when
 * the effect is disabled.
 */
@Composable
fun LingdongHost(
    listState: LazyListState,
    modifier: Modifier = Modifier,
    content: @Composable () -> Unit,
) {
    if (!LocalEnableLingdongContinuation.current) {
        content()
        return
    }

    val state = remember { LingdongState() }
    val maxSpeed = with(LocalDensity.current) { FULL_TAPER_SPEED_DP_PER_SECOND.dp.toPx() }

    Box(
        modifier = modifier.onGloballyPositioned { coordinates ->
            val top = coordinates.positionInWindow().y
            state.viewportTop = top
            state.viewportBottom = top + coordinates.size.height.toFloat()
        },
    ) {
        CompositionLocalProvider(LocalLingdongState provides state) {
            content()
        }
    }

    LaunchedEffect(listState, maxSpeed) {
        var previousPosition = Float.NaN
        var previousTime = 0L
        while (isActive) {
            if (state.energy <= 0.0001f) {
                snapshotFlow { scrollPosition(listState) }
                    .first { it != previousPosition }
            }
            withFrameNanos { frameTime ->
                val position = scrollPosition(listState)
                if (!previousPosition.isNaN() && previousTime != 0L) {
                    val dt = (frameTime - previousTime) / 1_000_000_000f
                    if (dt > 0f) {
                        val speed = (position - previousPosition) / dt
                        val target = (abs(speed) / maxSpeed).coerceIn(0f, 1f)
                        if (abs(speed) > maxSpeed * 0.01f) {
                            val directionTarget = if (speed > 0f) 1f else -1f
                            state.direction += (directionTarget - state.direction) *
                                (1f - exp(-dt / DIRECTION_TAU_SECONDS))
                        }
                        val tau = if (target > state.energy) RISE_TAU_SECONDS else FALL_TAU_SECONDS
                        state.energy += (target - state.energy) * (1f - exp(-dt / tau))
                    }
                }
                previousPosition = position
                previousTime = frameTime
            }
        }
    }
}

/**
 * Wraps a single list row so that it takes part in [LingdongHost]'s taper when enabled and stays
 * a plain composable otherwise.
 *
 * With [card] (COUI lists) the row fades in its own rounded card surface as the scroll energy
 * rises, while the group container fades out (see CouiListGroup). At rest the original grouped
 * card is untouched, so turning the effect on does not change the idle appearance.
 */
@Composable
fun LingdongRow(
    modifier: Modifier = Modifier,
    card: Boolean = true,
    content: @Composable () -> Unit,
) {
    val state = LocalLingdongState.current
    if (state == null) {
        content()
        return
    }
    val location = remember { LingdongLocation() }
    Box(
        modifier = modifier
            .fillMaxWidth()
            .onGloballyPositioned { coordinates ->
                location.centerY = coordinates.positionInWindow().y + coordinates.size.height / 2f
                location.height = coordinates.size.height.toFloat()
            },
    ) {
        Box(
            modifier = Modifier
                .fillMaxWidth()
                .graphicsLayer {
                    val energy = state.energy
                    if (energy <= 0.0001f) {
                        scaleX = 1f
                    } else {
                        val height = (state.viewportBottom - state.viewportTop).coerceAtLeast(1f)
                        val progress = ((location.centerY - state.viewportTop) / height).coerceIn(0f, 1f)
                        // 0.5 + direction * (progress - 0.5) interpolates between the two
                        // anchors while a reversal is in flight (direction is smoothed).
                        val taper = (0.5f + state.direction * (progress - 0.5f)).coerceIn(0f, 1f)
                        val heightFactor = (ROW_REFERENCE_HEIGHT_DP.dp.toPx() / location.height.coerceAtLeast(1f))
                            .coerceIn(MIN_HEIGHT_FACTOR, 1f)
                        scaleX = (1f - energy * MAX_TAPER * taper * heightFactor).coerceAtLeast(MIN_SCALE)
                    }
                },
        ) {
            if (card) {
                Box(
                    modifier = Modifier
                        .matchParentSize()
                        .graphicsLayer { alpha = state.energy.coerceIn(0f, 1f) }
                        .clip(CouiPageDefaults.shape)
                        .background(CouiPageDefaults.themeColors(CouiTheme.isDark).card),
                )
            }
            content()
        }
    }
}
