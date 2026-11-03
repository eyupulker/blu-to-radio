package com.blutoradio.btfm.ui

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
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.rounded.Send
import androidx.compose.material.icons.outlined.Check
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.blutoradio.btfm.link.Conn
import com.blutoradio.btfm.link.DeviceState
import com.blutoradio.btfm.link.Transmitter
import com.blutoradio.btfm.link.TransmitterViewModel
import java.util.Locale

// ---- health ------------------------------------------------------------------------------

@Composable
fun HealthScreen(vm: TransmitterViewModel, s: DeviceState, onBack: () -> Unit, onOpenConsole: () -> Unit) {
    Column(
        Modifier
            .fillMaxSize()
            .verticalScroll(rememberScrollState())
            .statusBarsPadding()
            .navigationBarsPadding()
            .padding(horizontal = 20.dp),
    ) {
        ScreenHeader("Health", onBack)
        val issue = healthIssue(s)
        Text(
            if (issue == null) "Running smoothly" else "Worth a look",
            style = Type.section.copy(fontSize = 24.sp),
            color = if (issue == null) Palette.Vfd else Palette.Warn,
            modifier = Modifier.padding(top = 8.dp),
        )
        Detail(
            issue ?: "No dropouts, ticks or restarts since this firmware was flashed.",
            Modifier.padding(top = 4.dp),
            color = Palette.Paper,
        )

        SectionTitle("Audio")
        StatGrid(
            listOf(
                "Buffer" to "${Math.round(s.bufferMs)} ms",
                "Clock drift" to String.format(Locale.US, "%+.0f ppm", s.driftPpm),
                "Ran dry" to "${s.underruns}",
                "Samples dropped" to "${s.dropped}",
                "Ticks during music" to "${s.resyncsMusic}",
                "Ticks in total" to "${s.resyncs}",
                "Phone sends" to "${s.sampleRate} Hz",
                "Peak level" to if (s.peakDb < -90) "silent" else "${fmt1(s.peakDb)} dB",
            ),
        )
        Detail("Ticks while no phone is connected come from Bluetooth looking for phones; they stop once one connects.")

        SectionTitle("Signal")
        StatGrid(
            listOf(
                "On air" to String.format(Locale.US, "%.3f MHz", s.onAirMhz),
                "Deviation" to "±${Math.round(s.devKhz)} kHz",
                "Music's share" to "${Math.round(s.audioShare * 100)}%",
                "RDS groups sent" to "${s.rdsGroups}",
            ),
        )

        SectionTitle("Restarts since flashing")
        StatGrid(
            listOf(
                "Starts" to "${s.starts}",
                "Crashes" to "${s.crashes}",
                "Got stuck" to "${s.watchdogs}",
                "Power dips" to "${s.powerDips}",
            ),
            warn = setOf("Crashes", "Got stuck", "Power dips"),
        )
        Detail(
            "Last start: ${s.lastReset}" + (if (s.resetNote.isNotEmpty()) " (${s.resetNote})" else "") + ".",
            color = Palette.Paper,
        )
        if (s.crashRecord) {
            SecondaryButton(
                "Show the crash record",
                onClick = {
                    vm.sendRaw("crash")
                    onOpenConsole()
                },
                modifier = Modifier.padding(top = 14.dp),
            )
        }

        SectionTitle("Device")
        StatGrid(
            listOf(
                "Firmware" to s.firmware,
                "Running for" to uptime(s.uptimeS),
                "Free memory" to "${s.freeHeap / 1024} KB",
            ),
        )
        Spacer(Modifier.height(32.dp))
    }
}

@Composable
private fun StatGrid(items: List<Pair<String, String>>, warn: Set<String> = emptySet()) {
    Column(Modifier.fillMaxWidth().padding(top = 4.dp, bottom = 8.dp)) {
        items.chunked(2).forEachIndexed { i, row ->
            if (i > 0) Hairline()
            Row(Modifier.fillMaxWidth()) {
                row.forEach { (label, value) ->
                    val bad = label in warn && value != "0"
                    Stat(label, value, Modifier.weight(1f), if (bad) Palette.Warn else Palette.Paper)
                }
                if (row.size == 1) Spacer(Modifier.weight(1f))
            }
        }
    }
}

// ---- console ----------------------------------------------------------------------------

@Composable
fun ConsoleScreen(vm: TransmitterViewModel, online: Boolean, onBack: () -> Unit) {
    val log by vm.log.collectAsStateWithLifecycle()
    val list = rememberLazyListState()
    LaunchedEffect(log.size) { if (log.isNotEmpty()) list.scrollToItem(log.size - 1) }
    var input by rememberSaveable { mutableStateOf("") }
    fun send() {
        vm.sendRaw(input)
        input = ""
    }
    Column(
        Modifier
            .fillMaxSize()
            .statusBarsPadding()
            .navigationBarsPadding()
            .imePadding()
            .padding(horizontal = 20.dp),
    ) {
        ScreenHeader("Console", onBack)
        Detail("The transmitter's own text commands. Type help for the list.", Modifier.padding(bottom = 10.dp))
        LazyColumn(
            state = list,
            modifier = Modifier
                .weight(1f)
                .fillMaxWidth()
                .clip(RoundedCornerShape(16.dp))
                .background(Palette.Glass)
                .padding(horizontal = 12.dp, vertical = 10.dp),
        ) {
            items(log) { l ->
                Text(
                    if (l.outgoing) "› ${l.text}" else l.text,
                    fontFamily = FontFamily.Monospace,
                    fontSize = 12.sp,
                    lineHeight = 16.sp,
                    color = if (l.outgoing) Palette.Needle else Palette.Paper.copy(alpha = 0.85f),
                    modifier = Modifier.padding(top = if (l.outgoing) 8.dp else 0.dp),
                )
            }
        }
        LazyRow(Modifier.padding(top = 10.dp), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            items(listOf("status", "help", "rf", "rds", "crash")) { c ->
                Box(
                    Modifier
                        .clip(RoundedCornerShape(50))
                        .border(1.dp, Palette.Bezel, RoundedCornerShape(50))
                        .clickable(enabled = online) { vm.sendRaw(c) }
                        .padding(horizontal = 14.dp, vertical = 8.dp),
                ) { Text(c, fontFamily = FontFamily.Monospace, fontSize = 13.sp, color = Palette.Paper) }
            }
        }
        OutlinedTextField(
            value = input,
            onValueChange = { input = it.replace("\n", "") },
            placeholder = { Text("Command", color = Palette.Dust) },
            singleLine = true,
            enabled = online,
            colors = textFieldColors(),
            textStyle = Type.body.copy(fontFamily = FontFamily.Monospace),
            keyboardOptions = KeyboardOptions(imeAction = ImeAction.Send, autoCorrectEnabled = false),
            keyboardActions = KeyboardActions(onSend = { send() }),
            trailingIcon = {
                IconButton(onClick = { send() }, enabled = online && input.isNotBlank()) {
                    Icon(Icons.AutoMirrored.Rounded.Send, contentDescription = "Send", tint = Palette.Needle)
                }
            },
            modifier = Modifier.fillMaxWidth().padding(top = 10.dp, bottom = 12.dp),
        )
    }
}

// ---- connecting and choosing a transmitter -------------------------------------------------

/** What the app needs from the activity: permission and Bluetooth prompts. */
interface Prompts {
    fun requestPermissions()
    fun enableBluetooth()
    fun search()
}

/** Shown until the transmitter first answers: what's missing and how to fix it. */
@Composable
fun ConnectScreen(vm: TransmitterViewModel, conn: Conn, prompts: Prompts) {
    Column(
        Modifier
            .fillMaxSize()
            .verticalScroll(rememberScrollState())
            .statusBarsPadding()
            .navigationBarsPadding()
            .padding(horizontal = 20.dp),
    ) {
        Text("BT-FM", style = Type.screenTitle, color = Palette.Paper, modifier = Modifier.padding(top = 18.dp, bottom = 18.dp))
        DarkDisplay()
        val (title, body) = when (conn) {
            Conn.NeedsPermission -> "Allow nearby devices" to
                "BT-FM talks to your transmitter over Bluetooth. Android asks once."
            Conn.BluetoothOff -> "Bluetooth is off" to "Turn it on to reach the transmitter."
            Conn.NoDevice -> "Pair your transmitter" to
                "Power it up and search. While no phone is connected to it, it shows up as “BT-FM” and its frequency."
            is Conn.Connecting -> "Connecting to ${conn.name.ifEmpty { "the transmitter" }}" to "This takes a few seconds."
            is Conn.Connected -> "Connecting to ${conn.name}" to "Waiting for its first answer."
            is Conn.Unreachable -> "Can't reach ${conn.name}" to
                "Check that it has power and is close by. Retrying on its own."
        }
        Row(Modifier.padding(top = 28.dp), verticalAlignment = Alignment.CenterVertically) {
            Text(title, style = Type.section.copy(fontSize = 24.sp), color = Palette.Paper, modifier = Modifier.weight(1f))
            if (conn is Conn.Connecting || conn is Conn.Connected) {
                CircularProgressIndicator(color = Palette.Needle, strokeWidth = 2.5.dp, modifier = Modifier.size(24.dp))
            }
        }
        Detail(body, Modifier.padding(top = 6.dp), color = Palette.Paper)
        when (conn) {
            Conn.NeedsPermission -> PrimaryButton("Allow", prompts::requestPermissions, Modifier.padding(top = 20.dp))
            Conn.BluetoothOff -> PrimaryButton("Turn on Bluetooth", prompts::enableBluetooth, Modifier.padding(top = 20.dp))
            is Conn.Unreachable -> PrimaryButton("Try now", vm::retry, Modifier.padding(top = 20.dp))
            else -> {}
        }
        if (conn == Conn.NoDevice || conn is Conn.Unreachable) {
            TransmitterList(vm, prompts)
        }
        Spacer(Modifier.height(32.dp))
    }
}

/** The display window, switched off: what the user is about to bring to life. */
@Composable
private fun DarkDisplay() {
    val shape = RoundedCornerShape(26.dp)
    Box(
        Modifier
            .fillMaxWidth()
            .clip(shape)
            .background(Brush.verticalGradient(listOf(Color(0xFF0B1A17), Palette.Glass)))
            .border(1.dp, Brush.verticalGradient(listOf(Color(0x2EFFFFFF), Color(0x08FFFFFF))), shape)
            .padding(horizontal = 20.dp, vertical = 22.dp),
    ) {
        Column {
            SevenSegmentFrequency(188.8f, 88.dp, Modifier.fillMaxWidth(), power = 0f)
            Spacer(Modifier.height(22.dp))
            DotMatrixLine("", cells = 8, lit = false)
        }
    }
}

@Composable
fun DevicesScreen(vm: TransmitterViewModel, prompts: Prompts, onBack: () -> Unit) {
    Column(
        Modifier
            .fillMaxSize()
            .verticalScroll(rememberScrollState())
            .statusBarsPadding()
            .navigationBarsPadding()
            .padding(horizontal = 20.dp),
    ) {
        ScreenHeader("Transmitters", onBack)
        TransmitterList(vm, prompts)
    }
}

@Composable
private fun TransmitterList(vm: TransmitterViewModel, prompts: Prompts) {
    val paired by vm.paired.collectAsStateWithLifecycle()
    val found by vm.found.collectAsStateWithLifecycle()
    val searching by vm.searching.collectAsStateWithLifecycle()
    val pairing by vm.pairing.collectAsStateWithLifecycle()
    val conn by vm.conn.collectAsStateWithLifecycle()
    var searched by rememberSaveable { mutableStateOf(false) }
    val current = (conn as? Conn.Connected)?.name

    if (paired.isNotEmpty()) {
        SectionTitle("Paired")
        paired.forEachIndexed { i, t ->
            if (i > 0) Hairline()
            DeviceRow(t, if (t.name == current) "Connected" else "Tap to use this one", t.name == current) {
                vm.choose(t.address)
            }
        }
    }
    SectionTitle("Nearby")
    Detail("A transmitter is only visible while no phone is connected to it.", Modifier.padding(bottom = 8.dp))
    val newOnes = found.filter { f -> paired.none { it.address == f.address } }
    newOnes.forEachIndexed { i, t ->
        if (i > 0) Hairline()
        DeviceRow(t, if (pairing == t.address) "Pairing… confirm on screen if asked" else "Tap to pair", false) {
            vm.pair(t.address)
        }
    }
    if (searched && !searching && newOnes.isEmpty()) {
        Detail("None found. Is it powered, and is no other phone connected to it?", color = Palette.Paper)
    }
    Row(Modifier.padding(top = 14.dp), verticalAlignment = Alignment.CenterVertically) {
        if (searching) {
            CircularProgressIndicator(color = Palette.Needle, strokeWidth = 2.5.dp, modifier = Modifier.size(22.dp))
            Text("Searching…", style = Type.body, color = Palette.Paper, modifier = Modifier.padding(start = 12.dp).weight(1f))
            SecondaryButton("Stop", vm::stopSearch)
        } else {
            PrimaryButton("Search", {
                searched = true
                prompts.search()
            })
        }
    }
}

@Composable
private fun DeviceRow(t: Transmitter, detail: String, selected: Boolean, onClick: () -> Unit) {
    Row(
        Modifier.fillMaxWidth().clickable(onClick = onClick).padding(vertical = 14.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Column(Modifier.weight(1f)) {
            Text(t.name, style = Type.rowTitle, color = Palette.Paper)
            Detail(detail)
        }
        if (selected) Icon(Icons.Outlined.Check, contentDescription = "In use", tint = Palette.Vfd)
    }
}
