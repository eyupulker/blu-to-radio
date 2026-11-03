package com.blutoradio.btfm.ui

import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.expandVertically
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.shrinkVertically
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.outlined.BluetoothSearching
import androidx.compose.material.icons.outlined.Check
import androidx.compose.material.icons.outlined.ChevronLeft
import androidx.compose.material.icons.outlined.ChevronRight
import androidx.compose.material.icons.outlined.ExpandMore
import androidx.compose.material.icons.outlined.MonitorHeart
import androidx.compose.material.icons.outlined.Terminal
import androidx.compose.material.icons.rounded.Pause
import androidx.compose.material.icons.rounded.PlayArrow
import androidx.compose.material.icons.rounded.SkipNext
import androidx.compose.material.icons.rounded.SkipPrevious
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.rotate
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalFocusManager
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.KeyboardCapitalization
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.blutoradio.btfm.link.Conn
import com.blutoradio.btfm.link.DeviceState
import com.blutoradio.btfm.link.RfCheck
import com.blutoradio.btfm.link.TransmitterViewModel
import java.util.Locale
import kotlin.math.log10
import kotlin.math.pow

@Composable
fun HomeScreen(
    vm: TransmitterViewModel,
    s: DeviceState,
    conn: Conn,
    rf: RfCheck,
    power: Float,
    introDone: Boolean,
    onOpenHealth: () -> Unit,
    onOpenConsole: () -> Unit,
    onOpenDevices: () -> Unit,
) {
    val online = conn is Conn.Connected
    var tuning by remember { mutableStateOf<Float?>(null) }
    Column(
        Modifier
            .fillMaxSize()
            .verticalScroll(rememberScrollState())
            .statusBarsPadding()
            .navigationBarsPadding()
            .padding(horizontal = 20.dp),
    ) {
        TopBar(conn, healthIssue = healthIssue(s) != null, onOpenHealth, onOpenConsole, onOpenDevices)
        DisplayPanel(s, tuning ?: s.mhz, power)
        TuningScale(
            mhz = s.mhz,
            enabled = online,
            onTuning = { tuning = it },
            onTune = { if (Math.round(it * 10) != Math.round(s.mhz * 10)) vm.setFrequency(it) },
            modifier = Modifier.padding(top = 18.dp),
            startAtBandEdge = !introDone,
        )
        Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
            IconButton(onClick = { vm.setFrequency(s.mhz - 0.1f) }, enabled = online && s.mhz > 87.55f) {
                Icon(Icons.Outlined.ChevronLeft, contentDescription = "Down 0.1 MHz", tint = Palette.Paper)
            }
            Detail("Drag the scale to tune", Modifier.weight(1f), color = Palette.Dust)
            IconButton(onClick = { vm.setFrequency(s.mhz + 0.1f) }, enabled = online && s.mhz < 107.95f) {
                Icon(Icons.Outlined.ChevronRight, contentDescription = "Up 0.1 MHz", tint = Palette.Paper)
            }
        }

        BroadcastSection(vm, s, online)
        NowPlayingSection(vm, s, online)
        SoundSection(vm, s, online)
        RdsSection(vm, s, online)
        TransmitterSection(vm, s, online, rf)

        Spacer(Modifier.height(36.dp))
        Detail(
            "Firmware ${s.firmware}, running for ${uptime(s.uptimeS)}.",
            Modifier.padding(bottom = 24.dp),
        )
    }
}

// ---- top bar and display ----------------------------------------------------------------

@Composable
private fun TopBar(
    conn: Conn,
    healthIssue: Boolean,
    onOpenHealth: () -> Unit,
    onOpenConsole: () -> Unit,
    onOpenDevices: () -> Unit,
) {
    val (dot, status) = when (conn) {
        is Conn.Connected -> Palette.Vfd to "Connected"
        is Conn.Connecting -> Palette.Warn to "Reconnecting…"
        is Conn.Unreachable -> Palette.Warn to "Out of reach, retrying"
        Conn.BluetoothOff -> Palette.Warn to "Bluetooth is off"
        else -> Palette.Warn to "Not connected"
    }
    Row(Modifier.fillMaxWidth().padding(top = 10.dp, bottom = 18.dp), verticalAlignment = Alignment.CenterVertically) {
        Column(Modifier.weight(1f)) {
            Text("BT-FM", style = Type.screenTitle, color = Palette.Paper)
            Row(verticalAlignment = Alignment.CenterVertically, modifier = Modifier.padding(top = 2.dp)) {
                StatusDot(dot)
                Spacer(Modifier.width(7.dp))
                Detail(status)
            }
        }
        Box {
            IconButton(onClick = onOpenHealth) {
                Icon(Icons.Outlined.MonitorHeart, contentDescription = "Health", tint = Palette.Paper)
            }
            if (healthIssue) StatusDot(Palette.Warn, Modifier.align(Alignment.TopEnd).padding(top = 10.dp, end = 10.dp))
        }
        IconButton(onClick = onOpenConsole) {
            Icon(Icons.Outlined.Terminal, contentDescription = "Console", tint = Palette.Paper)
        }
        IconButton(onClick = onOpenDevices) {
            Icon(Icons.AutoMirrored.Outlined.BluetoothSearching, contentDescription = "Transmitters", tint = Palette.Paper)
        }
    }
}

@Composable
private fun Annunciator(text: String, on: Boolean, power: Float) {
    Text(
        text,
        style = Type.annunciator,
        color = if (on) Palette.Vfd.copy(alpha = power) else Palette.VfdGhost.copy(alpha = 0.16f),
        modifier = Modifier.padding(end = 14.dp),
    )
}

/** The transmitter as the car radio will show it: frequency, RDS name and text, level. */
@Composable
fun DisplayPanel(s: DeviceState, mhz: Float, power: Float) {
    val shape = RoundedCornerShape(26.dp)
    Box(
        Modifier
            .fillMaxWidth()
            .clip(shape)
            .background(Brush.verticalGradient(listOf(Color(0xFF0B1A17), Palette.Glass)))
            .border(1.dp, Brush.verticalGradient(listOf(Color(0x2EFFFFFF), Color(0x08FFFFFF))), shape)
            .padding(horizontal = 20.dp, vertical = 18.dp),
    ) {
        Column {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Annunciator("ST", s.stereo, power)
                Annunciator("RDS", s.rds, power)
                Annunciator("TONE", s.tone, power)
                Spacer(Modifier.weight(1f))
                Annunciator("MHz", true, power)
            }
            SevenSegmentFrequency(mhz, 88.dp, Modifier.fillMaxWidth().padding(top = 14.dp), power)
            Spacer(Modifier.height(22.dp))
            DotMatrixLine(s.ps.trim(), cells = 8, lit = s.rds, power = power)
            Spacer(Modifier.height(10.dp))
            DotMatrixLine(s.rt.trim(), cells = 22, lit = s.rds && s.rt.isNotBlank(), power = power)
            Spacer(Modifier.height(18.dp))
            LevelBar(s.peakDb, active = s.playing || s.tone, power = power)
        }
    }
}

// ---- sections ---------------------------------------------------------------------------

@Composable
private fun BroadcastSection(vm: TransmitterViewModel, s: DeviceState, online: Boolean) {
    SectionTitle("Broadcast")
    Segmented(
        listOf("Mono", "Stereo"), if (s.wantStereo) 1 else 0, online,
        onSelect = { vm.setStereo(it == 1) }, modifier = Modifier.padding(top = 10.dp),
    )
    Detail(
        if (s.wantStereo) "Left and right channels. About 12 dB quieter than mono, so turn the radio up."
        else "Loudest and cleanest. The best choice in the car.",
        Modifier.padding(top = 8.dp),
    )
    SwitchRow(
        "RDS",
        "Station name and song title on the radio's display. Shares the signal like stereo does, so it's quieter too.",
        s.wantRds, online, { vm.setRds(it) },
    )
    if (s.paused && (s.wantStereo || s.wantRds)) {
        Detail(
            "Paused after the phone dropped out. Comes back by itself once music plays for 2 seconds.",
            Modifier.padding(bottom = 8.dp), color = Palette.Warn,
        )
    }
}

@Composable
private fun NowPlayingSection(vm: TransmitterViewModel, s: DeviceState, online: Boolean) {
    SectionTitle("Now playing")
    if (!s.phoneConnected) {
        Detail(
            "No phone is streaming. Choose “BT-FM ${fmt1(s.mhz)}” in your phone's Bluetooth settings to play music through it.",
            Modifier.padding(top = 6.dp),
        )
        return
    }
    Row(Modifier.fillMaxWidth().padding(top = 8.dp), verticalAlignment = Alignment.CenterVertically) {
        Column(Modifier.weight(1f).padding(end = 8.dp)) {
            Text(
                s.title.ifBlank { if (s.playing) "Playing" else "Paused" },
                style = Type.rowTitle, color = Palette.Paper, maxLines = 1, overflow = TextOverflow.Ellipsis,
            )
            if (s.artist.isNotBlank()) {
                Detail(s.artist, Modifier.padding(top = 2.dp))
            }
        }
        IconButton(onClick = { vm.media("prev") }, enabled = online) {
            Icon(Icons.Rounded.SkipPrevious, contentDescription = "Previous", tint = Palette.Paper)
        }
        Box(
            Modifier
                .size(52.dp)
                .clip(CircleShape)
                .background(Palette.Needle)
                .clickable(enabled = online) { vm.media(if (s.playing) "pause" else "play") },
            contentAlignment = Alignment.Center,
        ) {
            Icon(
                if (s.playing) Icons.Rounded.Pause else Icons.Rounded.PlayArrow,
                contentDescription = if (s.playing) "Pause" else "Play",
                tint = Palette.Asphalt,
                modifier = Modifier.size(28.dp),
            )
        }
        IconButton(onClick = { vm.media("next") }, enabled = online) {
            Icon(Icons.Rounded.SkipNext, contentDescription = "Next", tint = Palette.Paper)
        }
    }
}

@Composable
private fun SoundSection(vm: TransmitterViewModel, s: DeviceState, online: Boolean) {
    SectionTitle("Sound")
    SwitchRow(
        "Fixed volume",
        "Always sends full level; set loudness with the radio's knob. Less hiss than turning the phone down.",
        s.volumeFixed, online, { vm.setVolumeFixed(it) },
    )
    Hairline()
    SwitchRow(
        "Auto level",
        "Lifts quiet songs by up to 12 dB.",
        s.agc, online, { vm.setAgc(it) },
        readout = if (s.agc && s.playing && s.agcDb > 0.05f) "+${fmt1(s.agcDb)} dB" else null,
    )
    Hairline()
    SwitchRow(
        "Treble limiter",
        "Keeps loud cymbals and “s” sounds from pushing the whole song down.",
        s.trebleLimiter, online, { vm.setTrebleLimiter(it) },
        readout = if (s.trebleLimiter && s.trebleDb < -0.5f) "${fmt1(s.trebleDb)} dB" else null,
    )
    Hairline()
    val gainDb = if (s.gain > 0f) 20f * log10(s.gain) else -12f
    SliderRow(
        "Input gain", gainDb.coerceIn(-12f, 12f), -12f..12f, steps = 47, enabled = online,
        format = { (if (it > 0.05f) "+" else "") + fmt1(it) + " dB" },
        onDone = { vm.setGain(10f.pow(it / 20f)) },
    )
}

@Composable
private fun RdsSection(vm: TransmitterViewModel, s: DeviceState, online: Boolean) {
    val focus = LocalFocusManager.current
    SectionTitle("RDS text")
    if (!s.wantRds) Detail("Turn on RDS above to send these.", Modifier.padding(top = 2.dp, bottom = 6.dp))

    var name by rememberSaveable(s.psSet) { mutableStateOf(s.psSet) }
    val nameChanged = name.trim() != s.psSet && name.isNotBlank()
    OutlinedTextField(
        value = name,
        onValueChange = { name = it.replace("\n", "").take(8) },
        label = { Text("Station name") },
        supportingText = { Text("${name.length}/8 characters", color = Palette.Dust) },
        singleLine = true,
        enabled = online,
        colors = textFieldColors(),
        textStyle = Type.rowTitle,
        keyboardOptions = KeyboardOptions(capitalization = KeyboardCapitalization.Characters, imeAction = ImeAction.Done),
        keyboardActions = KeyboardActions(onDone = {
            vm.setStationName(name)
            focus.clearFocus()
        }),
        trailingIcon = {
            if (nameChanged) {
                IconButton(onClick = {
                    vm.setStationName(name)
                    focus.clearFocus()
                }) { Icon(Icons.Outlined.Check, contentDescription = "Send name", tint = Palette.Needle) }
            }
        },
        modifier = Modifier.fillMaxWidth().padding(top = 8.dp),
    )

    var custom by remember(s.rtFixed.isNotEmpty()) { mutableStateOf(s.rtFixed.isNotEmpty()) }
    Text("Scrolling text", style = Type.rowTitle, color = Palette.Paper, modifier = Modifier.padding(top = 14.dp, bottom = 8.dp))
    Segmented(
        listOf("Song title", "My own text"), if (custom) 1 else 0, online,
        onSelect = {
            custom = it == 1
            if (!custom && s.rtFixed.isNotEmpty()) vm.setRadioText("")
        },
    )
    AnimatedVisibility(custom, enter = fadeIn() + expandVertically(), exit = fadeOut() + shrinkVertically()) {
        var text by rememberSaveable(s.rtFixed) { mutableStateOf(s.rtFixed) }
        val changed = text.trim() != s.rtFixed && text.isNotBlank()
        OutlinedTextField(
            value = text,
            onValueChange = { text = it.replace("\n", " ").take(64) },
            label = { Text("Text") },
            supportingText = { Text("${text.length}/64 characters", color = Palette.Dust) },
            enabled = online,
            colors = textFieldColors(),
            textStyle = Type.body,
            keyboardOptions = KeyboardOptions(imeAction = ImeAction.Done),
            keyboardActions = KeyboardActions(onDone = {
                if (text.isNotBlank()) vm.setRadioText(text)
                focus.clearFocus()
            }),
            trailingIcon = {
                if (changed) {
                    IconButton(onClick = {
                        vm.setRadioText(text)
                        focus.clearFocus()
                    }) { Icon(Icons.Outlined.Check, contentDescription = "Send text", tint = Palette.Needle) }
                }
            },
            modifier = Modifier.fillMaxWidth().padding(top = 10.dp),
        )
    }
    if (!custom) Detail("Artist and title of the song playing, sent as you skip tracks.", Modifier.padding(top = 8.dp))
}

@Composable
private fun TransmitterSection(vm: TransmitterViewModel, s: DeviceState, online: Boolean, rf: RfCheck) {
    var open by rememberSaveable { mutableStateOf(false) }
    val turn by animateFloatAsState(if (open) 180f else 0f, label = "chevron")
    Row(
        Modifier.fillMaxWidth().clickable { open = !open }.padding(top = 36.dp, bottom = 4.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Text("Transmitter", style = Type.section, color = Palette.Paper, modifier = Modifier.weight(1f))
        Icon(Icons.Outlined.ExpandMore, contentDescription = if (open) "Collapse" else "Expand", tint = Palette.Dust, modifier = Modifier.rotate(turn))
    }
    if (!open) {
        Detail("Deviation, RF power, programme code, test tone and the RF self-test.")
        return
    }
    SliderRow(
        "Max deviation", s.maxDevKhz, 5f..75f, steps = 69, enabled = online,
        format = { "${Math.round(it)} kHz" },
        onDone = { vm.setMaxDeviation(Math.round(it).toFloat()) },
        detail = "75 kHz is the FM standard; less is quieter. Stereo and RDS always use ±19 kHz.",
    )
    Hairline(Modifier.padding(top = 10.dp))
    Text("RF power", style = Type.rowTitle, color = Palette.Paper, modifier = Modifier.padding(top = 14.dp, bottom = 8.dp))
    Segmented(listOf("5 mA", "10 mA", "20 mA", "40 mA"), s.drive.coerceIn(0, 3), online, onSelect = { vm.setDrive(it) })
    Detail("Drive strength of the antenna pin. More reaches further.", Modifier.padding(top = 8.dp, bottom = 10.dp))
    Hairline()
    val focus = LocalFocusManager.current
    var pi by rememberSaveable(s.pi) { mutableStateOf(s.pi) }
    val piValid = pi.matches(Regex("[0-9A-Fa-f]{4}"))
    OutlinedTextField(
        value = pi,
        onValueChange = { v -> pi = v.filter { it.isLetterOrDigit() }.take(4).uppercase() },
        label = { Text("Programme code (PI)") },
        supportingText = { Text("4 hex digits. Radios use it to tell stations apart.", color = Palette.Dust) },
        singleLine = true,
        enabled = online,
        isError = !piValid,
        colors = textFieldColors(),
        textStyle = Type.rowTitle,
        keyboardOptions = KeyboardOptions(capitalization = KeyboardCapitalization.Characters, imeAction = ImeAction.Done),
        keyboardActions = KeyboardActions(onDone = {
            if (piValid) vm.setPi(pi)
            focus.clearFocus()
        }),
        trailingIcon = {
            if (piValid && pi.uppercase() != s.pi) {
                IconButton(onClick = {
                    vm.setPi(pi)
                    focus.clearFocus()
                }) { Icon(Icons.Outlined.Check, contentDescription = "Send code", tint = Palette.Needle) }
            }
        },
        modifier = Modifier.fillMaxWidth().padding(top = 14.dp, bottom = 6.dp),
    )
    Hairline()
    SwitchRow(
        "Test tone",
        "Plays 1 kHz instead of the music. In stereo it's on the left channel only, to check separation.",
        s.tone, online, { vm.setTone(it) },
    )
    Hairline()
    RfCheckRow(vm, online, rf)
}

@Composable
private fun RfCheckRow(vm: TransmitterViewModel, online: Boolean, rf: RfCheck) {
    Row(Modifier.fillMaxWidth().padding(vertical = 14.dp), verticalAlignment = Alignment.CenterVertically) {
        Column(Modifier.weight(1f).padding(end = 12.dp)) {
            Text("RF self-test", style = Type.rowTitle, color = Palette.Paper)
            Detail("Measures the carrier and the modulation with the chip's own counter. Mutes the music for 2 seconds.")
        }
        if (rf == RfCheck.Running) {
            CircularProgressIndicator(color = Palette.Needle, strokeWidth = 2.5.dp, modifier = Modifier.size(28.dp))
        } else {
            SecondaryButton("Run", onClick = { vm.runRfCheck() }, enabled = online)
        }
    }
    if (rf is RfCheck.Done) {
        val color = if (rf.pass) Palette.Vfd else Palette.Warn
        Column(
            Modifier
                .fillMaxWidth()
                .clip(RoundedCornerShape(14.dp))
                .border(1.dp, color.copy(alpha = 0.4f), RoundedCornerShape(14.dp))
                .padding(14.dp),
            verticalArrangement = Arrangement.spacedBy(6.dp),
        ) {
            Text(if (rf.pass) "Passed" else "Failed", style = Type.rowTitle, color = color)
            Detail("Carrier: ${rf.carrier}", color = Palette.Paper)
            Detail("Deviation: ${rf.deviation}", color = Palette.Paper)
        }
    }
}

// ---- helpers ----------------------------------------------------------------------------

fun fmt1(v: Float): String = String.format(Locale.US, "%.1f", v)

fun uptime(s: Long): String = when {
    s < 60 -> "$s s"
    s < 3600 -> "${s / 60} min"
    s < 86400 -> "${s / 3600} h ${s % 3600 / 60} min"
    else -> "${s / 86400} d ${s % 86400 / 3600} h"
}

/** What's worth a look in the health screen, or null if all is well. */
fun healthIssue(s: DeviceState): String? = when {
    s.crashes > 0 -> "It crashed ${s.crashes}× since this firmware was flashed."
    s.watchdogs > 0 -> "It restarted itself ${s.watchdogs}× after getting stuck."
    s.powerDips > 0 -> "The power supply dipped ${s.powerDips}×; try a better cable or charger."
    s.underruns > 0 -> "The music ran dry ${s.underruns}× (Bluetooth too slow)."
    s.resyncsMusic > 0 -> "There were ${s.resyncsMusic} short ticks during music."
    else -> null
}
