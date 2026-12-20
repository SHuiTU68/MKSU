package me.weishu.kernelsu.ui.component.coui

import androidx.compose.foundation.layout.heightIn
import androidx.compose.material3.Icon
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalWindowInfo
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.unit.dp
import com.itos.coui.R as CouiR

/** COUIX helper: the small pop-up indicator used by the COUI dropdown rows. */
@Composable
internal fun CouiPopupIcon(modifier: Modifier = Modifier, contentDescription: String? = null) {
    Icon(painterResource(CouiR.drawable.coui_pop_up_next), contentDescription, modifier)
}

private val CouiMenuWindowVerticalMargin = 96.dp

/** COUIX helper: keeps a COUI menu inside the window height. */
@Composable
internal fun rememberCouiMenuHeightModifier(): Modifier {
    val windowHeight = LocalWindowInfo.current.containerSize.height
    val density = LocalDensity.current
    return remember(windowHeight, density) {
        if (windowHeight <= 0) {
            Modifier
        } else {
            Modifier.heightIn(
                max = with(density) {
                    (windowHeight - CouiMenuWindowVerticalMargin.roundToPx())
                        .coerceAtLeast(0)
                        .toDp()
                },
            )
        }
    }
}
