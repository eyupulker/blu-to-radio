package com.blutoradio.btfm.link

import android.annotation.SuppressLint
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothSocket
import java.io.BufferedReader
import java.io.Closeable
import java.io.IOException
import java.io.InputStreamReader
import java.util.UUID

/**
 * Line-based Bluetooth serial (SPP) connection to the transmitter's console: the same
 * text commands as its USB console, one per line.
 */
class SppLink private constructor(private val socket: BluetoothSocket) : Closeable {
    private val reader = BufferedReader(InputStreamReader(socket.inputStream, Charsets.UTF_8))
    private val out = socket.outputStream

    /** Blocks until a whole line arrives; null when the connection is gone. */
    fun readLine(): String? = reader.readLine()

    @Synchronized
    fun send(line: String) {
        out.write((line.replace('\n', ' ').replace('\r', ' ') + "\n").toByteArray(Charsets.UTF_8))
        out.flush()
    }

    override fun close() {
        runCatching { socket.close() }
    }

    companion object {
        private val SPP_UUID: UUID = UUID.fromString("00001101-0000-1000-8000-00805F9B34FB")

        /**
         * Connects (blocking, a few seconds at most). [onSocket] gets each socket before
         * its connect() so a caller can close it to abort.
         */
        @SuppressLint("MissingPermission")
        fun open(device: BluetoothDevice, onSocket: (BluetoothSocket?) -> Unit): SppLink {
            // The transmitter's console needs no extra authentication; some phones only
            // manage the "insecure" variant.
            val makers = listOf<() -> BluetoothSocket>(
                { device.createRfcommSocketToServiceRecord(SPP_UUID) },
                { device.createInsecureRfcommSocketToServiceRecord(SPP_UUID) },
            )
            var last: IOException? = null
            for (make in makers) {
                val s = make()
                onSocket(s)
                try {
                    s.connect()
                    onSocket(null)
                    return SppLink(s)
                } catch (e: IOException) {
                    last = e
                    runCatching { s.close() }
                }
            }
            onSocket(null)
            throw last ?: IOException("connect failed")
        }
    }
}
