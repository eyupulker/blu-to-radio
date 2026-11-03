package com.blutoradio.btfm.ui

import androidx.activity.compose.BackHandler
import androidx.compose.animation.AnimatedContent
import androidx.compose.animation.core.Animatable
import androidx.compose.animation.core.keyframes
import androidx.compose.animation.core.tween
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.togetherWith
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.widthIn
import androidx.compose.ui.Alignment
import androidx.compose.ui.unit.dp
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.blutoradio.btfm.link.Conn
import com.blutoradio.btfm.link.TransmitterViewModel

@Composable
fun BtFmApp(vm: TransmitterViewModel, prompts: Prompts) {
    val conn by vm.conn.collectAsStateWithLifecycle()
    val state by vm.state.collectAsStateWithLifecycle()
    var screen by rememberSaveable { mutableStateOf("home") }
    var introDone by rememberSaveable { mutableStateOf(false) }
    BackHandler(enabled = screen != "home") { screen = "home" }

    // The one staged moment: the display powers up like a car radio's, with a flicker,
    // when the transmitter first answers.
    val power = remember { Animatable(if (introDone) 1f else 0f) }
    val hasState = state != null
    LaunchedEffect(hasState) {
        if (hasState && power.value < 1f) {
            power.animateTo(1f, keyframes {
                durationMillis = 900
                0.75f at 70
                0.1f at 140
                0.9f at 230
                0.35f at 320
                1f at 650
            })
        }
    }

    // One column, never wider than a phone held upright (centred in landscape).
    Box(Modifier.fillMaxSize().background(Palette.Asphalt), contentAlignment = Alignment.TopCenter) {
        Box(Modifier.fillMaxHeight().widthIn(max = 560.dp)) {
            Screens(vm, prompts, conn, power.value, introDone, { introDone = true }, screen, { screen = it })
        }
    }
}

@Composable
private fun Screens(
    vm: TransmitterViewModel,
    prompts: Prompts,
    conn: Conn,
    power: Float,
    introDone: Boolean,
    onIntroDone: () -> Unit,
    screen: String,
    go: (String) -> Unit,
) {
    val state by vm.state.collectAsStateWithLifecycle()
    val rf by vm.rf.collectAsStateWithLifecycle()
    Box(Modifier.fillMaxSize()) {
        val s = state
        if (s == null) {
            ConnectScreen(vm, conn, prompts)
            return@Box
        }
        AnimatedContent(
            targetState = screen,
            transitionSpec = { fadeIn(tween(200)) togetherWith fadeOut(tween(140)) },
            label = "screen",
        ) { target ->
            when (target) {
                "health" -> HealthScreen(vm, s, onBack = { go("home") }, onOpenConsole = { go("console") })
                "console" -> ConsoleScreen(vm, conn is Conn.Connected, onBack = { go("home") })
                "devices" -> DevicesScreen(vm, prompts, onBack = { go("home") })
                else -> {
                    HomeScreen(
                        vm, s, conn, rf, power, introDone,
                        onOpenHealth = { go("health") },
                        onOpenConsole = { go("console") },
                        onOpenDevices = { go("devices") },
                    )
                    LaunchedEffect(Unit) { onIntroDone() }
                }
            }
        }
    }
}
