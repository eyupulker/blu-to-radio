package com.blutoradio.btfm.ui

import android.view.HapticFeedbackConstants
import androidx.compose.animation.core.Animatable
import androidx.compose.animation.core.FastOutSlowInEasing
import androidx.compose.animation.core.Spring
import androidx.compose.animation.core.spring
import androidx.compose.animation.core.tween
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.gestures.detectHorizontalDragGestures
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.runtime.snapshotFlow
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.input.pointer.util.VelocityTracker
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalView
import androidx.compose.ui.text.TextLayoutResult
import androidx.compose.ui.text.drawText
import androidx.compose.ui.text.rememberTextMeasurer
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.blutoradio.btfm.link.TransmitterViewModel.Companion.MAX_MHZ
import com.blutoradio.btfm.link.TransmitterViewModel.Companion.MIN_MHZ
import kotlinx.coroutines.launch
import kotlin.math.abs
import kotlin.math.ceil
import kotlin.math.floor

private fun snap(mhz: Float) = Math.round(mhz.coerceIn(MIN_MHZ, MAX_MHZ) * 10) / 10f

/**
 * The FM band as a dial scale under a fixed needle. Drag or fling it to tune; it
 * clicks (haptically) at every 0.1 MHz and settles on one. [onTuning] reports the
 * frequency under the needle while it moves (null once settled), [onTune] the
 * final one.
 */
@Composable
fun TuningScale(
    mhz: Float,
    enabled: Boolean,
    onTuning: (Float?) -> Unit,
    onTune: (Float) -> Unit,
    modifier: Modifier = Modifier,
    startAtBandEdge: Boolean = false,
) {
    val density = LocalDensity.current
    val pxPerMhz = with(density) { 130.dp.toPx() }
    val pos = remember { Animatable(if (startAtBandEdge) MIN_MHZ else mhz) }
    var touching by remember { mutableStateOf(false) }
    var swept by remember { mutableStateOf(!startAtBandEdge) }
    val scope = rememberCoroutineScope()
    val view = LocalView.current
    val tuning by rememberUpdatedState(onTuning)
    val tune by rememberUpdatedState(onTune)

    // Follow the transmitter; the first time, sweep across the band to it.
    LaunchedEffect(mhz) {
        if (touching) return@LaunchedEffect
        pos.animateTo(mhz, tween(if (swept) 350 else 1100, easing = FastOutSlowInEasing))
        swept = true
    }
    // A click for every 0.1 MHz passed under the needle by hand.
    LaunchedEffect(Unit) {
        var last = -1
        snapshotFlow { Math.round(pos.value * 10) }.collect { t ->
            if (touching) {
                if (last >= 0 && t != last) view.performHapticFeedback(HapticFeedbackConstants.CLOCK_TICK)
                tuning(t / 10f)
            }
            last = t
        }
    }

    val textMeasurer = rememberTextMeasurer()
    val labels = remember { HashMap<Int, TextLayoutResult>() }
    val labelStyle = Type.readout.copy(fontSize = 14.sp, color = Palette.Dust)

    Canvas(
        modifier
            .fillMaxWidth()
            .height(76.dp)
            .pointerInput(enabled) {
                if (!enabled) return@pointerInput
                val tracker = VelocityTracker()
                fun settle(velocity: Float) {
                    scope.launch {
                        val target = snap(pos.value + velocity * 0.3f)
                        pos.animateTo(
                            target,
                            spring(dampingRatio = Spring.DampingRatioNoBouncy, stiffness = Spring.StiffnessLow),
                            initialVelocity = velocity,
                        )
                        touching = false
                        tuning(null)
                        tune(target)
                    }
                }
                detectHorizontalDragGestures(
                    onDragStart = {
                        touching = true
                        tracker.resetTracking()
                        scope.launch { pos.stop() }
                    },
                    onDragEnd = { settle(-tracker.calculateVelocity().x / pxPerMhz) },
                    onDragCancel = { settle(0f) },
                    onHorizontalDrag = { change, dx ->
                        change.consume()
                        tracker.addPosition(change.uptimeMillis, change.position)
                        scope.launch { pos.snapTo((pos.value - dx / pxPerMhz).coerceIn(MIN_MHZ, MAX_MHZ)) }
                    },
                )
            },
    ) {
        val cx = size.width / 2f
        val p = pos.value
        val halfSpan = cx / pxPerMhz
        val first = ceil((p - halfSpan) * 10).toInt().coerceAtLeast(Math.round(MIN_MHZ * 10))
        val last = floor((p + halfSpan) * 10).toInt().coerceAtMost(Math.round(MAX_MHZ * 10))
        val top = 24.dp.toPx()
        val stroke = 1.6.dp.toPx()
        for (k in first..last) {
            val x = cx + (k / 10f - p) * pxPerMhz
            val edge = abs(x - cx) / cx
            val fade = (1f - edge * edge).coerceIn(0f, 1f)
            val major = k % 10 == 0
            val half = k % 5 == 0
            val len = when {
                major -> 30.dp.toPx()
                half -> 20.dp.toPx()
                else -> 11.dp.toPx()
            }
            val color = (if (major) Palette.Paper else Palette.Dust).copy(alpha = (if (major) 0.9f else 0.55f) * fade)
            drawLine(color, Offset(x, top), Offset(x, top + len), strokeWidth = stroke, cap = StrokeCap.Round)
            if (major) {
                val layout = labels.getOrPut(k) { textMeasurer.measure((k / 10).toString(), labelStyle) }
                drawText(
                    layout,
                    topLeft = Offset(x - layout.size.width / 2f, 0f),
                    alpha = fade,
                )
            }
        }
        // the needle
        val needleTop = top - 6.dp.toPx()
        val needleBottom = size.height - 4.dp.toPx()
        drawLine(
            Palette.Needle.copy(alpha = 0.25f), Offset(cx, needleTop), Offset(cx, needleBottom),
            strokeWidth = 9.dp.toPx(), cap = StrokeCap.Round,
        )
        drawLine(
            Palette.Needle, Offset(cx, needleTop), Offset(cx, needleBottom),
            strokeWidth = 2.6.dp.toPx(), cap = StrokeCap.Round,
        )
        val tri = 6.dp.toPx()
        drawPath(
            Path().apply {
                moveTo(cx - tri, size.height)
                lineTo(cx + tri, size.height)
                lineTo(cx, size.height - tri * 1.4f)
                close()
            },
            Palette.Needle,
        )
    }
}
