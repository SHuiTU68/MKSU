package me.weishu.kernelsu.ui.component.couix

import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.shape.RoundedCornerShape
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
import androidx.compose.ui.draw.drawWithContent
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.RoundRect
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.drawscope.clipPath
import androidx.compose.ui.graphics.drawscope.translate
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
}

internal val LocalLingdongState = staticCompositionLocalOf<LingdongState?> { null }

private const val MAX_TAPER = 0.88f
private const val MIN_SCALE = 0.05f
private const val RISE_TAU_SECONDS = 0.06f
private const val FALL_TAU_SECONDS = 0.18f

/** How quickly the taper follows a reversal of the scroll direction. */
private const val DIRECTION_TAU_SECONDS = 0.10f

/** Scroll speed (dp/s) at which the taper reaches its maximum. */
private const val FULL_TAPER_SPEED_DP_PER_SECOND = 2600f

/**
 * Background hand-over between the group card and the per-row cards. It completes early in
 * the energy ramp so a full-width group backdrop never sits behind the shrinking rows.
 */
internal fun lingdongCardMix(energy: Float): Float = (energy.coerceIn(0f, 1f) / 0.25f).coerceIn(0f, 1f)

/** Horizontal scale of a row at its current viewport position. */
private fun LingdongState.rowScale(location: LingdongLocation): Float {
    val energy = energy
    if (energy <= 0.0001f) return 1f
    val viewportHeight = (viewportBottom - viewportTop).coerceAtLeast(1f)
    val progress = ((location.centerY - viewportTop) / viewportHeight).coerceIn(0f, 1f)
    // 0.5 + direction * (progress - 0.5) interpolates between the two anchors while a
    // reversal is in flight (direction is smoothed).
    val taper = (0.5f + direction * (progress - 0.5f)).coerceIn(0f, 1f)
    return (1f - energy * MAX_TAPER * taper).coerceAtLeast(MIN_SCALE)
}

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
 * Hosts the [LingdongRow] children of one screen-level list. The wrapper structure stays
 * stable whether the effect is enabled or not, so toggling the setting never recreates the
 * list items (including switch animations).
 */
@Composable
fun LingdongHost(
    listState: LazyListState,
    modifier: Modifier = Modifier,
    content: @Composable () -> Unit,
) {
    val enabled = LocalEnableLingdongContinuation.current
    val state = remember { LingdongState() }
    val maxSpeed = with(LocalDensity.current) { FULL_TAPER_SPEED_DP_PER_SECOND.dp.toPx() }

    Box(
        modifier = modifier.onGloballyPositioned { coordinates ->
            val top = coordinates.positionInWindow().y
            state.viewportTop = top
            state.viewportBottom = top + coordinates.size.height.toFloat()
        },
    ) {
        CompositionLocalProvider(LocalLingdongState provides state.takeIf { enabled }) {
            content()
        }
    }

    LaunchedEffect(listState, maxSpeed, enabled) {
        if (!enabled) {
            state.energy = 0f
            return@LaunchedEffect
        }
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
 * a plain composable otherwise. The row keeps the same composition structure in both states, so
 * enabling or disabling the effect does not recreate row content.
 *
 * With [card] (COUI lists) the row fades in its own rounded card surface as the scroll energy
 * rises, while the group container fades out (see CouiListGroup). At rest the original grouped
 * card is untouched, so turning the effect on does not change the idle appearance.
 *
 * Row content slides along the shrinking left edge and is progressively clipped from the right
 * instead of being squashed horizontally, so text and controls stay crisp while still moving
 * together with the card.
 */
@Composable
fun LingdongRow(
    modifier: Modifier = Modifier,
    card: Boolean = true,
    content: @Composable () -> Unit,
) {
    val state = LocalLingdongState.current
    val location = remember { LingdongLocation() }
    val cornerRadius = with(LocalDensity.current) { (if (card) 10.dp else 16.dp).toPx() }
    val clipRegion = remember { Path() }
    Box(
        modifier = modifier
            .fillMaxWidth()
            .onGloballyPositioned { coordinates ->
                location.centerY = coordinates.positionInWindow().y + coordinates.size.height / 2f
            },
    ) {
        if (card) {
            Box(
                modifier = Modifier
                    .matchParentSize()
                    .graphicsLayer {
                        alpha = state?.let { lingdongCardMix(it.energy) } ?: 0f
                        scaleX = state?.rowScale(location) ?: 1f
                    }
                    .clip(RoundedCornerShape(10.dp))
                    .background(CouiPageDefaults.themeColors(CouiTheme.isDark).card),
            )
        }
        Box(
            modifier = Modifier
                .fillMaxWidth()
                .drawWithContent {
                    val scale = state?.rowScale(location) ?: 1f
                    if (scale >= 0.999f) {
                        drawContent()
                    } else {
                        val inset = size.width * (1f - scale) / 2f
                        val visibleWidth = size.width - inset * 2f
                        val radius = minOf(cornerRadius, visibleWidth / 2f, size.height / 2f)
                        clipRegion.reset()
                        clipRegion.addRoundRect(
                            RoundRect(
                                left = inset,
                                top = 0f,
                                right = size.width - inset,
                                bottom = size.height,
                                cornerRadius = CornerRadius(radius, radius),
                            ),
                        )
                        clipPath(clipRegion) {
                            translate(left = inset) {
                                this@drawWithContent.drawContent()
                            }
                        }
                    }
                },
        ) {
            content()
        }
    }
}
