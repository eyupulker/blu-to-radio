package com.blutoradio.btfm.ui

import androidx.compose.animation.animateColorAsState
import androidx.compose.animation.core.tween
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.outlined.ArrowBack
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextFieldDefaults
import androidx.compose.material3.Slider
import androidx.compose.material3.SliderDefaults
import androidx.compose.material3.Switch
import androidx.compose.material3.SwitchDefaults
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

@Composable
fun SectionTitle(text: String, modifier: Modifier = Modifier) {
    Text(text, style = Type.section, color = Palette.Paper, modifier = modifier.padding(top = 36.dp, bottom = 4.dp))
}

@Composable
fun Hairline(modifier: Modifier = Modifier) {
    Box(modifier.fillMaxWidth().height(1.dp).background(Palette.Bezel.copy(alpha = 0.6f)))
}

@Composable
fun Detail(text: String, modifier: Modifier = Modifier, color: Color = Palette.Dust) {
    Text(text, style = Type.small, color = color, modifier = modifier)
}

@Composable
fun switchColors() = SwitchDefaults.colors(
    checkedThumbColor = Palette.Paper,
    checkedTrackColor = Palette.Needle,
    checkedBorderColor = Palette.Needle,
    uncheckedThumbColor = Palette.Dust,
    uncheckedTrackColor = Palette.Asphalt,
    uncheckedBorderColor = Palette.Bezel,
)

@Composable
fun SwitchRow(
    title: String,
    detail: String?,
    checked: Boolean,
    enabled: Boolean,
    onChange: (Boolean) -> Unit,
    readout: String? = null,
) {
    Row(
        Modifier
            .fillMaxWidth()
            .clickable(enabled = enabled, role = Role.Switch) { onChange(!checked) }
            .padding(vertical = 14.dp)
            .alpha(if (enabled) 1f else 0.5f),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Column(Modifier.weight(1f).padding(end = 12.dp)) {
            Text(title, style = Type.rowTitle, color = Palette.Paper)
            if (detail != null) Detail(detail, Modifier.padding(top = 2.dp))
        }
        if (readout != null) {
            Text(readout, style = Type.readout, color = Palette.Vfd, modifier = Modifier.padding(end = 12.dp))
        }
        Switch(checked = checked, onCheckedChange = onChange, enabled = enabled, colors = switchColors())
    }
}

/** A slider that only reports when let go (each change is a command to the transmitter). */
@Composable
fun SliderRow(
    title: String,
    value: Float,
    range: ClosedFloatingPointRange<Float>,
    steps: Int,
    enabled: Boolean,
    format: (Float) -> String,
    onDone: (Float) -> Unit,
    detail: String? = null,
) {
    var local by remember(value) { mutableFloatStateOf(value) }
    Column(Modifier.fillMaxWidth().padding(top = 14.dp, bottom = 6.dp).alpha(if (enabled) 1f else 0.5f)) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Text(title, style = Type.rowTitle, color = Palette.Paper, modifier = Modifier.weight(1f))
            Text(format(local), style = Type.readout, color = Palette.Paper)
        }
        Slider(
            value = local,
            onValueChange = { local = it },
            onValueChangeFinished = { onDone(local) },
            valueRange = range,
            steps = steps,
            enabled = enabled,
            colors = SliderDefaults.colors(
                thumbColor = Palette.Needle,
                activeTrackColor = Palette.Needle,
                inactiveTrackColor = Palette.Bezel,
                activeTickColor = Color.Transparent,
                inactiveTickColor = Color.Transparent,
            ),
        )
        if (detail != null) Detail(detail)
    }
}

/** Two to four mutually exclusive choices; the chosen one lights needle-orange. */
@Composable
fun Segmented(options: List<String>, selected: Int, enabled: Boolean, onSelect: (Int) -> Unit, modifier: Modifier = Modifier) {
    val shape = RoundedCornerShape(12.dp)
    Row(
        modifier
            .fillMaxWidth()
            .height(46.dp)
            .clip(shape)
            .background(Palette.Console)
            .border(1.dp, Palette.Bezel, shape)
            .padding(3.dp)
            .alpha(if (enabled) 1f else 0.5f),
    ) {
        options.forEachIndexed { i, label ->
            val sel = i == selected
            val bg by animateColorAsState(if (sel) Palette.Needle else Color.Transparent, tween(180), label = "seg")
            Box(
                Modifier
                    .weight(1f)
                    .fillMaxHeight()
                    .clip(RoundedCornerShape(9.dp))
                    .background(bg)
                    .clickable(enabled = enabled && !sel, role = Role.RadioButton) { onSelect(i) },
                contentAlignment = Alignment.Center,
            ) {
                Text(
                    label,
                    style = Type.rowTitle.copy(fontSize = 16.sp),
                    color = if (sel) Palette.Asphalt else Palette.Paper,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
            }
        }
    }
}

@Composable
fun PrimaryButton(text: String, onClick: () -> Unit, modifier: Modifier = Modifier, enabled: Boolean = true) {
    Button(
        onClick = onClick,
        enabled = enabled,
        shape = RoundedCornerShape(12.dp),
        colors = ButtonDefaults.buttonColors(
            containerColor = Palette.Needle,
            contentColor = Palette.Asphalt,
            disabledContainerColor = Palette.Bezel,
            disabledContentColor = Palette.Dust,
        ),
        modifier = modifier.height(48.dp),
    ) { Text(text, style = Type.rowTitle.copy(fontSize = 16.sp)) }
}

@Composable
fun SecondaryButton(text: String, onClick: () -> Unit, modifier: Modifier = Modifier, enabled: Boolean = true) {
    OutlinedButton(
        onClick = onClick,
        enabled = enabled,
        shape = RoundedCornerShape(12.dp),
        border = androidx.compose.foundation.BorderStroke(1.dp, Palette.Bezel),
        colors = ButtonDefaults.outlinedButtonColors(contentColor = Palette.Paper),
        modifier = modifier.height(48.dp),
    ) { Text(text, style = Type.rowTitle.copy(fontSize = 16.sp)) }
}

@Composable
fun textFieldColors() = OutlinedTextFieldDefaults.colors(
    focusedBorderColor = Palette.Needle,
    unfocusedBorderColor = Palette.Bezel,
    cursorColor = Palette.Needle,
    focusedTextColor = Palette.Paper,
    unfocusedTextColor = Palette.Paper,
    focusedLabelColor = Palette.Needle,
    unfocusedLabelColor = Palette.Dust,
    focusedContainerColor = Palette.Console,
    unfocusedContainerColor = Palette.Console,
)

@Composable
fun StatusDot(color: Color, modifier: Modifier = Modifier) {
    Box(modifier.size(8.dp).clip(CircleShape).background(color))
}

/** Back arrow and title for the secondary screens. */
@Composable
fun ScreenHeader(title: String, onBack: () -> Unit) {
    Row(
        Modifier.fillMaxWidth().padding(top = 8.dp, bottom = 8.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        IconButton(onClick = onBack, modifier = Modifier.padding(start = 0.dp)) {
            Icon(Icons.AutoMirrored.Outlined.ArrowBack, contentDescription = "Back", tint = Palette.Paper)
        }
        Spacer(Modifier.width(4.dp))
        Text(title, style = Type.screenTitle, color = Palette.Paper)
    }
}

@Composable
fun Stat(label: String, value: String, modifier: Modifier = Modifier, valueColor: Color = Palette.Paper) {
    Column(modifier.padding(vertical = 12.dp), verticalArrangement = Arrangement.spacedBy(2.dp)) {
        Detail(label)
        Text(value, style = Type.bigReadout, color = valueColor, maxLines = 1, overflow = TextOverflow.Ellipsis)
    }
}
