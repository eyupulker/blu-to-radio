package com.blutoradio.btfm.link

import android.Manifest
import android.annotation.SuppressLint
import android.app.Application
import android.bluetooth.BluetoothAdapter
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothSocket
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageManager
import android.os.Build
import android.os.SystemClock
import androidx.core.content.ContextCompat
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.coroutineScope
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import kotlinx.coroutines.withTimeoutOrNull
import java.io.IOException
import java.util.Locale

sealed interface Conn {
    data object NeedsPermission : Conn
    data object BluetoothOff : Conn
    data object NoDevice : Conn
    data class Connecting(val name: String) : Conn
    data class Connected(val name: String) : Conn
    data class Unreachable(val name: String) : Conn
}

data class Transmitter(val address: String, val name: String, val paired: Boolean)

data class LogLine(val text: String, val outgoing: Boolean)

sealed interface RfCheck {
    data object Idle : RfCheck
    data object Running : RfCheck
    data class Done(val pass: Boolean, val carrier: String, val deviation: String) : RfCheck
}

/**
 * Keeps one Bluetooth serial connection to the transmitter while the app is open,
 * polls its state with 'j' a few times a second and sends the user's changes.
 */
class TransmitterViewModel(app: Application) : AndroidViewModel(app) {
    private val adapter: BluetoothAdapter? = app.getSystemService(BluetoothManager::class.java)?.adapter
    private val prefs = app.getSharedPreferences("btfm", Context.MODE_PRIVATE)

    private val _conn = MutableStateFlow<Conn>(Conn.Connecting(""))
    val conn: StateFlow<Conn> = _conn.asStateFlow()
    private val _state = MutableStateFlow<DeviceState?>(null)
    val state: StateFlow<DeviceState?> = _state.asStateFlow()
    private val _log = MutableStateFlow<List<LogLine>>(emptyList())
    val log: StateFlow<List<LogLine>> = _log.asStateFlow()
    private val _rf = MutableStateFlow<RfCheck>(RfCheck.Idle)
    val rf: StateFlow<RfCheck> = _rf.asStateFlow()
    private val _paired = MutableStateFlow<List<Transmitter>>(emptyList())
    val paired: StateFlow<List<Transmitter>> = _paired.asStateFlow()
    private val _found = MutableStateFlow<List<Transmitter>>(emptyList())
    val found: StateFlow<List<Transmitter>> = _found.asStateFlow()
    private val _searching = MutableStateFlow(false)
    val searching: StateFlow<Boolean> = _searching.asStateFlow()
    private val _pairing = MutableStateFlow<String?>(null) // address being paired
    val pairing: StateFlow<String?> = _pairing.asStateFlow()

    private var loop: Job? = null
    private var stopJob: Job? = null
    private val wake = Channel<Unit>(Channel.CONFLATED)
    @Volatile private var pendingSocket: BluetoothSocket? = null
    @Volatile private var link: SppLink? = null

    // Polling bookkeeping (under `lock`). A reply is "stale" when a command was queued
    // that the device had not yet received when it answered: its settings are then
    // ignored, so a switch the user just flipped doesn't flick back for a moment.
    private val lock = Any()
    private var outbox: Channel<String>? = null
    private var queued = 0L
    private var written = 0L
    private var pollOutstanding = false
    private var pollCovers = -1L
    private var pollAt = 0L
    private var lastReply = 0L
    private val rfLines = mutableListOf<String>()

    private val receiver = object : BroadcastReceiver() {
        @SuppressLint("MissingPermission")
        override fun onReceive(c: Context, i: Intent) {
            when (i.action) {
                BluetoothDevice.ACTION_FOUND, BluetoothDevice.ACTION_NAME_CHANGED -> {
                    val d = i.device() ?: return
                    val name = i.getStringExtra(BluetoothDevice.EXTRA_NAME) ?: d.safeName() ?: return
                    if (!isTransmitterName(name)) return
                    val t = Transmitter(d.address, name, d.bondState == BluetoothDevice.BOND_BONDED)
                    _found.update { list -> list.filter { it.address != t.address } + t }
                }
                BluetoothAdapter.ACTION_DISCOVERY_FINISHED -> _searching.value = false
                BluetoothDevice.ACTION_BOND_STATE_CHANGED -> {
                    val d = i.device() ?: return
                    when (i.getIntExtra(BluetoothDevice.EXTRA_BOND_STATE, -1)) {
                        BluetoothDevice.BOND_BONDED -> if (d.address == _pairing.value) {
                            _pairing.value = null
                            choose(d.address)
                        }
                        BluetoothDevice.BOND_NONE -> if (d.address == _pairing.value) _pairing.value = null
                    }
                    refreshPaired()
                }
                BluetoothAdapter.ACTION_STATE_CHANGED -> wake.trySend(Unit)
            }
        }
    }

    init {
        val filter = IntentFilter().apply {
            addAction(BluetoothDevice.ACTION_FOUND)
            addAction(BluetoothDevice.ACTION_NAME_CHANGED)
            addAction(BluetoothAdapter.ACTION_DISCOVERY_FINISHED)
            addAction(BluetoothDevice.ACTION_BOND_STATE_CHANGED)
            addAction(BluetoothAdapter.ACTION_STATE_CHANGED)
        }
        ContextCompat.registerReceiver(app, receiver, filter, ContextCompat.RECEIVER_EXPORTED)
    }

    // ---- lifecycle -------------------------------------------------------------

    fun onForeground() {
        stopJob?.cancel()
        stopJob = null
        if (loop?.isActive != true) loop = viewModelScope.launch { connectLoop() }
        wake.trySend(Unit)
    }

    /** Keeps the link for a little while, so a quick look at another app doesn't drop it. */
    fun onBackground() {
        stopJob?.cancel()
        stopJob = viewModelScope.launch {
            delay(20_000)
            shutdown()
        }
    }

    fun retry() {
        wake.trySend(Unit)
    }

    private fun shutdown() {
        loop?.cancel()
        loop = null
        pendingSocket?.close()
        link?.close()
        stopSearch()
    }

    override fun onCleared() {
        shutdown()
        runCatching { getApplication<Application>().unregisterReceiver(receiver) }
    }

    // ---- connection --------------------------------------------------------------

    private suspend fun waitWake(ms: Long) {
        withTimeoutOrNull(ms) { wake.receive() }
    }

    private suspend fun connectLoop() {
        var backoff = 1500L
        while (true) {
            val device = pickDevice()
            if (device == null) {
                waitWake(1500)
                continue
            }
            val name = device.safeName() ?: "BT-FM"
            if (_conn.value !is Conn.Unreachable) _conn.value = Conn.Connecting(name)
            val l = try {
                withContext(Dispatchers.IO) { SppLink.open(device) { pendingSocket = it } }
            } catch (e: IOException) {
                null
            } catch (e: SecurityException) {
                null
            }
            if (l == null) {
                _conn.value = Conn.Unreachable(name)
                waitWake(backoff)
                backoff = (backoff * 2).coerceAtMost(4000)
                continue
            }
            backoff = 1500L
            prefs.edit().putString("address", device.address).apply()
            runSession(l, name)
            _conn.value = Conn.Connecting(name)
            waitWake(500)
        }
    }

    private suspend fun runSession(l: SppLink, name: String) = coroutineScope {
        val box = Channel<String>(Channel.UNLIMITED)
        synchronized(lock) {
            link = l
            outbox = box
            queued = 0
            written = 0
            pollOutstanding = false
            pollCovers = -1
            lastReply = SystemClock.elapsedRealtime()
        }
        _conn.value = Conn.Connected(name)
        val writer = launch(Dispatchers.IO) {
            try {
                for (cmd in box) {
                    synchronized(lock) {
                        if (cmd == POLL) {
                            pollCovers = written
                            pollAt = SystemClock.elapsedRealtime()
                        } else {
                            written++
                        }
                    }
                    l.send(cmd)
                }
            } catch (e: IOException) {
                l.close()
            }
        }
        val poller = launch {
            while (isActive) {
                val now = SystemClock.elapsedRealtime()
                // Android only notices a vanished device after its link timeout (~20 s);
                // the transmitter answers within a second, so 6 s of silence means gone.
                if (now - synchronized(lock) { lastReply } > 6000) {
                    l.close()
                    break
                }
                synchronized(lock) {
                    if (!pollOutstanding || now - pollAt > 2500) {
                        pollOutstanding = true
                        pollAt = now
                        box.trySend(POLL)
                    }
                }
                delay(250)
            }
        }
        try {
            withContext(Dispatchers.IO) {
                while (true) onLine(l.readLine() ?: break)
            }
        } catch (e: IOException) {
            // connection dropped
        } finally {
            synchronized(lock) {
                link = null
                outbox = null
            }
            box.close()
            writer.cancel()
            poller.cancel()
            l.close()
            if (_rf.value == RfCheck.Running) _rf.value = RfCheck.Idle
            if (_conn.value is Conn.Connected) _conn.value = Conn.Connecting(name)
        }
    }

    private fun onLine(raw: String) {
        val line = raw.trimEnd('\r', '\n')
        if (line.startsWith("{")) {
            val s = DeviceState.parse(line) ?: return
            synchronized(lock) {
                val stale = queued > pollCovers
                lastReply = SystemClock.elapsedRealtime()
                pollOutstanding = false
                pollCovers = -1
                val old = _state.value
                _state.value = if (stale && old != null) s.keepSettingsOf(old) else s
            }
            return
        }
        if (line.isBlank() || line.startsWith("BT-FM console ready")) return
        appendLog(LogLine(line, outgoing = false))
        if (_rf.value == RfCheck.Running) {
            rfLines += line
            if (line.startsWith("RF check")) {
                _rf.value = RfCheck.Done(line.endsWith("PASS"), rfCarrier(rfLines), rfDeviation(rfLines))
            }
        }
    }

    private fun appendLog(l: LogLine) {
        _log.update { (it + l).takeLast(500) }
    }

    // ---- devices -------------------------------------------------------------------

    fun hasConnectPermission(): Boolean =
        Build.VERSION.SDK_INT < Build.VERSION_CODES.S || granted(Manifest.permission.BLUETOOTH_CONNECT)

    fun hasSearchPermission(): Boolean = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
        granted(Manifest.permission.BLUETOOTH_SCAN)
    } else {
        granted(Manifest.permission.ACCESS_FINE_LOCATION)
    }

    private fun granted(p: String) =
        ContextCompat.checkSelfPermission(getApplication(), p) == PackageManager.PERMISSION_GRANTED

    @SuppressLint("MissingPermission")
    private fun pickDevice(): BluetoothDevice? {
        val a = adapter
        if (!hasConnectPermission()) {
            _conn.value = Conn.NeedsPermission
            return null
        }
        if (a == null || !a.isEnabled) {
            _conn.value = Conn.BluetoothOff
            return null
        }
        val bonded = refreshPaired()
        val saved = prefs.getString("address", null)
        val dev = bonded.firstOrNull { it.address == saved } ?: bonded.firstOrNull()
        if (dev == null) _conn.value = Conn.NoDevice
        return dev
    }

    @SuppressLint("MissingPermission")
    fun refreshPaired(): List<BluetoothDevice> {
        val a = adapter ?: return emptyList()
        if (!hasConnectPermission() || !a.isEnabled) return emptyList()
        val list = try {
            a.bondedDevices.orEmpty().filter { isTransmitterName(it.safeName()) }
        } catch (e: SecurityException) {
            emptyList()
        }
        _paired.value = list.map { Transmitter(it.address, it.safeName() ?: "BT-FM", true) }
        return list
    }

    /** Use this transmitter from now on (it must be paired). */
    fun choose(address: String) {
        val changed = prefs.getString("address", null) != address
        prefs.edit().putString("address", address).apply()
        if (changed) {
            _state.value = null
            link?.close()
        }
        wake.trySend(Unit)
    }

    @SuppressLint("MissingPermission")
    fun startSearch(): Boolean {
        val a = adapter ?: return false
        if (!hasSearchPermission() || !a.isEnabled) return false
        return try {
            a.cancelDiscovery()
            _found.value = emptyList()
            _searching.value = a.startDiscovery()
            _searching.value
        } catch (e: SecurityException) {
            false
        }
    }

    @SuppressLint("MissingPermission")
    fun stopSearch() {
        try {
            if (hasSearchPermission()) adapter?.cancelDiscovery()
        } catch (_: SecurityException) {
        }
        _searching.value = false
    }

    @SuppressLint("MissingPermission")
    fun pair(address: String) {
        val a = adapter ?: return
        try {
            val d = a.getRemoteDevice(address)
            if (d.bondState == BluetoothDevice.BOND_BONDED) {
                choose(address)
                return
            }
            stopSearch()
            _pairing.value = address
            if (!d.createBond()) _pairing.value = null
        } catch (e: SecurityException) {
            _pairing.value = null
        } catch (e: IllegalArgumentException) {
            _pairing.value = null
        }
    }

    // ---- commands --------------------------------------------------------------------

    private fun command(cmd: String, optimistic: (DeviceState) -> DeviceState = { it }): Boolean {
        synchronized(lock) {
            val box = outbox ?: return false
            queued++
            _state.value = _state.value?.let(optimistic)
            box.trySend(cmd)
        }
        appendLog(LogLine(cmd, outgoing = true))
        return true
    }

    private fun onOff(on: Boolean) = if (on) "on" else "off"

    fun setFrequency(mhz: Float) {
        val f = Math.round(mhz.coerceIn(MIN_MHZ, MAX_MHZ) * 10) / 10f
        command(String.format(Locale.US, "freq %.1f", f)) { it.copy(mhz = f) }
    }

    fun setStereo(on: Boolean) = command("stereo ${onOff(on)}") { it.copy(wantStereo = on) }
    fun setRds(on: Boolean) = command("rds ${onOff(on)}") { it.copy(wantRds = on) }
    fun setVolumeFixed(on: Boolean) =
        command(if (on) "volume fixed" else "volume phone") { it.copy(volumeFixed = on) }

    fun setAgc(on: Boolean) = command("agc ${onOff(on)}") { it.copy(agc = on) }
    fun setTrebleLimiter(on: Boolean) = command("hf ${onOff(on)}") { it.copy(trebleLimiter = on) }
    fun setGain(g: Float) = command(String.format(Locale.US, "gain %.2f", g)) { it.copy(gain = g) }
    fun setMaxDeviation(khz: Float) =
        command(String.format(Locale.US, "dev %.0f", khz)) { it.copy(maxDevKhz = khz) }

    fun setDrive(d: Int) = command("drive $d") { it.copy(drive = d) }
    fun setTone(on: Boolean) = command("tone ${onOff(on)}") { it.copy(tone = on) }
    fun setStationName(name: String) {
        val n = name.trim().take(8)
        if (n.isNotEmpty()) command("rds name $n") { it.copy(psSet = n) }
    }

    /** Fixed RadioText; blank = the song titles again. */
    fun setRadioText(text: String) {
        val t = text.trim().take(64)
        command(if (t.isEmpty()) "rds text" else "rds text $t") { it.copy(rtFixed = t) }
    }

    fun setPi(hex: String) {
        val h = hex.trim().uppercase()
        if (h.matches(Regex("[0-9A-F]{4}"))) command("rds pi $h") { it.copy(pi = h) }
    }

    fun media(action: String) {
        if (action in setOf("play", "pause", "next", "prev")) {
            command(action) { if (action == "play" || action == "pause") it.copy(playing = action == "play") else it }
        }
    }

    fun runRfCheck() {
        rfLines.clear()
        if (command("rf")) _rf.value = RfCheck.Running
    }

    fun sendRaw(text: String) {
        val t = text.trim()
        if (t.isNotEmpty()) command(t.take(150))
    }

    companion object {
        const val MIN_MHZ = 87.5f
        const val MAX_MHZ = 108.0f
        private const val POLL = "j"

        fun isTransmitterName(name: String?) = name?.startsWith("BT-FM") == true

        /** Permissions to ask for on the first start. */
        fun permissions(): Array<String> = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            arrayOf(Manifest.permission.BLUETOOTH_CONNECT, Manifest.permission.BLUETOOTH_SCAN)
        } else {
            arrayOf(Manifest.permission.ACCESS_FINE_LOCATION)
        }
    }
}

// "carrier on GPIO16: 108.0000 MHz (expected 108.0000 MHz, error -0.0 kHz)"
private fun rfCarrier(lines: List<String>): String {
    val l = lines.firstOrNull { it.startsWith("carrier") } ?: return ""
    val m = Regex("""([\d.]+) MHz \(expected [\d.]+ MHz, error [+-]?([\d.]+) kHz""").find(l)
        ?: return l.substringAfter(": ")
    return "${m.groupValues[1]} MHz, off by ${m.groupValues[2]} kHz"
}

// "10 Hz test tone: deviation +59.6 / -59.7 kHz (expected +/-60.0 kHz)"
private fun rfDeviation(lines: List<String>): String {
    val l = lines.firstOrNull { it.startsWith("10 Hz") } ?: return ""
    val m = Regex("""deviation \+?([\d.]+) / -?([\d.]+) kHz \(expected \+/-([\d.]+) kHz""").find(l)
        ?: return l.substringAfter("deviation ")
    return "+${m.groupValues[1]} / −${m.groupValues[2]} kHz, expected ±${m.groupValues[3]} kHz"
}

@SuppressLint("MissingPermission")
private fun BluetoothDevice.safeName(): String? = try {
    name
} catch (e: SecurityException) {
    null
}

private fun Intent.device(): BluetoothDevice? = if (Build.VERSION.SDK_INT >= 33) {
    getParcelableExtra(BluetoothDevice.EXTRA_DEVICE, BluetoothDevice::class.java)
} else {
    @Suppress("DEPRECATION")
    getParcelableExtra(BluetoothDevice.EXTRA_DEVICE)
}
