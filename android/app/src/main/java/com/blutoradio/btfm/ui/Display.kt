package com.blutoradio.btfm.ui

import android.graphics.BlurMaskFilter
import android.os.Build
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.tween
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.PointMode
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.asAndroidPath
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.drawIntoCanvas
import androidx.compose.ui.graphics.nativeCanvas
import androidx.compose.ui.graphics.toArgb
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.delay
import kotlin.math.max
import kotlin.math.min

// ---- glow -------------------------------------------------------------------------------

private fun glowPaint(color: Color, radius: Float) = android.graphics.Paint().apply {
    isAntiAlias = true
    this.color = color.copy(alpha = color.alpha * 0.6f).toArgb()
    maskFilter = BlurMaskFilter(radius, BlurMaskFilter.Blur.NORMAL)
}

// Blur on a hardware canvas needs Android 9; older phones get the crisp shape only.
private val canGlow = Build.VERSION.SDK_INT >= 28

private fun DrawScope.glowPath(path: Path, color: Color, radius: Float) {
    if (canGlow && color.alpha > 0.05f) {
        drawIntoCanvas { it.nativeCanvas.drawPath(path.asAndroidPath(), glowPaint(color, radius)) }
    }
    drawPath(path, color)
}

private fun DrawScope.glowDot(center: Offset, r: Float, color: Color, radius: Float) {
    if (canGlow && color.alpha > 0.05f) {
        drawIntoCanvas { it.nativeCanvas.drawCircle(center.x, center.y, r, glowPaint(color, radius)) }
    }
    drawCircle(color, r, center)
}

// ---- seven-segment frequency -----------------------------------------------------------

private val DIGIT_SEGMENTS = intArrayOf( // bit 6 = segment a ... bit 0 = segment g
    0b1111110, 0b0110000, 0b1101101, 0b1111001, 0b0110011,
    0b1011011, 0b1011111, 0b1110000, 0b1111111, 0b1111011,
)

/**
 * "108.0" as a vacuum-fluorescent display: four digit cells and a decimal point,
 * unlit segments faintly visible. [power] (0..1) dims the lit segments (power-on flicker).
 */
@Composable
fun SevenSegmentFrequency(mhz: Float, height: Dp, modifier: Modifier = Modifier, power: Float = 1f) {
    val tenths = Math.round(mhz * 10)
    Canvas(modifier.height(height)) {
        val h = size.height
        val w = h * 0.5f // digit cell
        val gap = h * 0.16f
        val dpRoom = h * 0.13f // extra room for the decimal point
        val total = 4 * w + 3 * gap + dpRoom
        var x = (size.width - total) / 2f
        val t = w * 0.2f // segment thickness
        val lit = Palette.Vfd.copy(alpha = power.coerceIn(0f, 1f))
        val digits = intArrayOf(tenths / 1000 % 10, tenths / 100 % 10, tenths / 10 % 10, tenths % 10)
        for (i in 0 until 4) {
            val bits = if (i == 0 && tenths < 1000) 0 else DIGIT_SEGMENTS[digits[i]]
            drawDigit(x, w, h, t, bits, lit)
            x += w + gap
            if (i == 2) {
                val r = t * 0.6f
                val c = Offset(x - gap * 0.55f + dpRoom * 0.5f, h - r)
                drawCircle(Palette.VfdGhost, r, c)
                glowDot(c, r, lit, t)
                x += dpRoom
            }
        }
    }
}

private fun DrawScope.drawDigit(x0: Float, w: Float, h: Float, t: Float, bits: Int, lit: Color) {
    val g = t * 0.16f
    val ht = t / 2f
    val skew = 0.07f // a slight italic lean, like most car displays
    fun path(vararg pts: Float) = Path().apply {
        for (i in pts.indices step 2) {
            val px = x0 + pts[i] + (h - pts[i + 1]) * skew
            if (i == 0) moveTo(px, pts[i + 1]) else lineTo(px, pts[i + 1])
        }
        close()
    }
    fun hSeg(xa: Float, xb: Float, y: Float) =
        path(xa, y, xa + ht, y - ht, xb - ht, y - ht, xb, y, xb - ht, y + ht, xa + ht, y + ht)
    fun vSeg(xc: Float, ya: Float, yb: Float) =
        path(xc, ya, xc + ht, ya + ht, xc + ht, yb - ht, xc, yb, xc - ht, yb - ht, xc - ht, ya + ht)
    val segs = arrayOf(
        hSeg(ht + g, w - ht - g, ht), // a
        vSeg(w - ht, ht + g, h / 2 - g), // b
        vSeg(w - ht, h / 2 + g, h - ht - g), // c
        hSeg(ht + g, w - ht - g, h - ht), // d
        vSeg(ht, h / 2 + g, h - ht - g), // e
        vSeg(ht, ht + g, h / 2 - g), // f
        hSeg(ht + g, w - ht - g, h / 2), // g
    )
    for (i in 0 until 7) {
        drawPath(segs[i], Palette.VfdGhost)
        if (bits and (1 shl (6 - i)) != 0) glowPath(segs[i], lit, t * 0.9f)
    }
}

// ---- dot-matrix text ---------------------------------------------------------------------

/**
 * A car radio's dot-matrix line: [cells] character cells of 5x9 dots. Text longer
 * than the line steps through it column by column, as RadioText does on most radios.
 * [lit] = false shows the bare matrix (nothing being sent).
 */
@Composable
fun DotMatrixLine(text: String, cells: Int, modifier: Modifier = Modifier, lit: Boolean = true, power: Float = 1f) {
    val cols = cells * 6 - 1
    val scrolls = lit && text.length > cells
    val content = if (scrolls) "$text     " else centred(text, cells)
    var shift by remember(content) { mutableIntStateOf(0) }
    if (scrolls) {
        LaunchedEffect(content) {
            delay(1200)
            while (true) {
                delay(75)
                shift = (shift + 1) % (content.length * 6)
            }
        }
    }
    Canvas(modifier.fillMaxWidth().aspectRatio(cols / DotFont.ROWS.toFloat())) {
        val pitch = size.width / cols
        val dot = pitch * 0.72f
        val ghost = ArrayList<Offset>(cols * DotFont.ROWS)
        val on = ArrayList<Offset>()
        val loop = content.length * 6
        for (cx in 0 until cols) {
            val x = (cx + 0.5f) * pitch
            val src = if (scrolls) (cx + shift) % loop else cx
            val ch = content.getOrElse(src / 6) { ' ' }
            val col = src % 6
            val bits = if (lit && col < 5) DotFont.rowBits(ch) else null
            for (r in 0 until DotFont.ROWS) {
                val y = (r + 0.5f) * pitch
                if (bits != null && (bits[r] shr (4 - col)) and 1 == 1) on += Offset(x, y) else ghost += Offset(x, y)
            }
        }
        drawPoints(ghost, PointMode.Points, Palette.VfdGhost, strokeWidth = dot, cap = StrokeCap.Round)
        val c = Palette.Vfd.copy(alpha = power.coerceIn(0f, 1f))
        drawPoints(on, PointMode.Points, c.copy(alpha = c.alpha * 0.2f), strokeWidth = dot * 2.2f, cap = StrokeCap.Round)
        drawPoints(on, PointMode.Points, c, strokeWidth = dot, cap = StrokeCap.Round)
    }
}

private fun centred(text: String, cells: Int): String {
    val t = text.take(cells)
    return (" ".repeat(max(0, (cells - t.length) / 2)) + t).padEnd(cells)
}

// ---- level meter -----------------------------------------------------------------------

/**
 * Segmented level bar, -36 to 0 dBFS, with a peak marker that holds and then falls.
 * The top segments (above -3 dB) light amber.
 */
@Composable
fun LevelBar(db: Float, active: Boolean, modifier: Modifier = Modifier, power: Float = 1f) {
    val target = if (active) ((db + 36f) / 36f).coerceIn(0f, 1f) else 0f
    val level = animateFloatAsState(target, tween(if (target > 0.01f) 140 else 700), label = "level")
    var peak by remember { mutableFloatStateOf(0f) }
    LaunchedEffect(Unit) {
        var holdUntil = 0L
        while (true) {
            delay(40)
            val now = System.currentTimeMillis()
            val l = level.value
            if (l >= peak) {
                peak = l
                holdUntil = now + 1200
            } else if (now > holdUntil) {
                peak = max(l, peak - 0.015f)
            }
        }
    }
    Canvas(modifier.fillMaxWidth().height(9.dp)) {
        val n = 36
        val gap = size.width * 0.0075f
        val segW = (size.width - gap * (n - 1)) / n
        val litCount = (level.value * n).toInt()
        val peakSeg = min(n - 1, (peak * n).toInt())
        val p = power.coerceIn(0f, 1f)
        for (i in 0 until n) {
            val base = if (i >= n - 3) Palette.Warn else Palette.Vfd
            val on = i < litCount || (active && i == peakSeg && peak > 0.03f)
            drawRoundRect(
                if (on) base.copy(alpha = p) else Palette.VfdGhost,
                Offset(i * (segW + gap), 0f), Size(segW, size.height), CornerRadius(1.5f),
            )
        }
    }
}
