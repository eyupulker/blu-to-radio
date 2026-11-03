package com.blutoradio.btfm.link

import org.json.JSONException
import org.json.JSONObject

/** Everything the transmitter reports in one 'j' reply (see print_json in src/fm/main.cpp). */
data class DeviceState(
    val firmware: String = "",
    val uptimeS: Long = 0,
    // transmitter: what the user set ...
    val mhz: Float = 108f,
    val wantStereo: Boolean = false,
    val wantRds: Boolean = false,
    val maxDevKhz: Float = 75f,
    val gain: Float = 1f,
    val drive: Int = 3,
    val tone: Boolean = false,
    val volumeFixed: Boolean = true,
    val agc: Boolean = true,
    val trebleLimiter: Boolean = true,
    val psSet: String = "BT-FM",
    val pi: String = "3BF0",
    val rtFixed: String = "",
    // ... and what is on air right now
    val onAirMhz: Float = 108f,
    val stereo: Boolean = false,
    val rds: Boolean = false,
    val paused: Boolean = false, // stereo/RDS paused after a dropped link
    val devKhz: Float = 75f,
    val audioShare: Float = 1f,
    val ps: String = "",
    val rt: String = "",
    val rdsGroups: Long = 0,
    // Bluetooth music
    val phoneConnected: Boolean = false,
    val playing: Boolean = false,
    val sampleRate: Int = 44100,
    val title: String = "",
    val artist: String = "",
    // levels since the previous reply, dB
    val peakDb: Float = -99f,
    val agcDb: Float = 0f,
    val limiterDb: Float = 0f,
    val trebleDb: Float = 0f,
    // health
    val bufferMs: Float = 0f,
    val driftPpm: Float = 0f,
    val underruns: Long = 0,
    val dropped: Long = 0,
    val resyncs: Long = 0,
    val resyncsMusic: Long = 0,
    val freeHeap: Long = 0,
    val starts: Long = 0,
    val crashes: Long = 0,
    val watchdogs: Long = 0,
    val powerDips: Long = 0,
    val crashRecord: Boolean = false,
    val lastReset: String = "",
    val resetNote: String = "",
) {
    /** This reply with the settings taken from [old] (used when a reply predates a command). */
    fun keepSettingsOf(old: DeviceState) = copy(
        mhz = old.mhz, wantStereo = old.wantStereo, wantRds = old.wantRds, maxDevKhz = old.maxDevKhz,
        gain = old.gain, drive = old.drive, tone = old.tone, volumeFixed = old.volumeFixed, agc = old.agc,
        trebleLimiter = old.trebleLimiter, psSet = old.psSet, pi = old.pi, rtFixed = old.rtFixed,
    )

    companion object {
        fun parse(line: String): DeviceState? = try {
            val j = JSONObject(line)
            fun b(k: String) = j.optInt(k, 0) != 0
            fun f(k: String, d: Float) = j.optDouble(k, d.toDouble()).toFloat()
            DeviceState(
                firmware = j.optString("fw"),
                uptimeS = j.optLong("up"),
                mhz = f("mhz", 108f),
                wantStereo = b("want_st"),
                wantRds = b("want_rds"),
                maxDevKhz = f("maxdev", 75f),
                gain = f("gain", 1f),
                drive = j.optInt("drive", 3),
                tone = b("tone"),
                volumeFixed = b("vol_fixed"),
                agc = b("agc"),
                trebleLimiter = b("hf"),
                psSet = j.optString("ps_set"),
                pi = j.optString("pi", "3BF0"),
                rtFixed = j.optString("rt_fixed"),
                onAirMhz = f("air", 108f),
                stereo = b("st"),
                rds = b("rds"),
                paused = b("paused"),
                devKhz = f("dev", 75f),
                audioShare = f("share", 1f),
                ps = j.optString("ps"),
                rt = j.optString("rt"),
                rdsGroups = j.optLong("groups"),
                phoneConnected = b("bt"),
                playing = b("play"),
                sampleRate = j.optInt("rate", 44100),
                title = j.optString("title"),
                artist = j.optString("artist"),
                peakDb = f("peak", -99f),
                agcDb = f("agc_db", 0f),
                limiterDb = f("lim_db", 0f),
                trebleDb = f("hf_db", 0f),
                bufferMs = f("buf_ms", 0f),
                driftPpm = f("ppm", 0f),
                underruns = j.optLong("under"),
                dropped = j.optLong("drop"),
                resyncs = j.optLong("resync"),
                resyncsMusic = j.optLong("resync_music"),
                freeHeap = j.optLong("heap"),
                starts = j.optLong("starts"),
                crashes = j.optLong("crashes"),
                watchdogs = j.optLong("wdogs"),
                powerDips = j.optLong("dips"),
                crashRecord = b("crash"),
                lastReset = j.optString("reset"),
                resetNote = j.optString("note"),
            )
        } catch (e: JSONException) {
            null
        }
    }
}
