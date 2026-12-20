package me.weishu.kernelsu.ui.util

import kotlin.math.pow

fun relativeLuminance(argb: Int): Double {
    fun linearize(c: Int): Double {
        val s = c / 255.0
        return if (s <= 0.03928) s / 12.92 else ((s + 0.055) / 1.055).pow(2.4)
    }

    val r = linearize((argb ushr 16) and 0xFF)
    val g = linearize((argb ushr 8) and 0xFF)
    val b = linearize(argb and 0xFF)
    return 0.2126 * r + 0.7152 * g + 0.0722 * b
}

fun contrastRatio(a: Int, b: Int): Double {
    val l1 = relativeLuminance(a)
    val l2 = relativeLuminance(b)
    val (hi, lo) = if (l1 >= l2) Pair(l1, l2) else Pair(l2, l1)
    return (hi + 0.05) / (lo + 0.05)
}
