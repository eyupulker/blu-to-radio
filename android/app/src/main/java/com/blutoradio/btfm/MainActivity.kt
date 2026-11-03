package com.blutoradio.btfm

import android.bluetooth.BluetoothAdapter
import android.content.Intent
import android.graphics.Color
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.SystemBarStyle
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts
import androidx.activity.viewModels
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.LifecycleEventObserver
import com.blutoradio.btfm.link.TransmitterViewModel
import com.blutoradio.btfm.ui.BtFmApp
import com.blutoradio.btfm.ui.BtFmTheme
import com.blutoradio.btfm.ui.Prompts

class MainActivity : ComponentActivity(), Prompts {
    private val vm: TransmitterViewModel by viewModels()
    private var searchAfterGrant = false

    private val permissionLauncher =
        registerForActivityResult(ActivityResultContracts.RequestMultiplePermissions()) {
            vm.retry()
            if (searchAfterGrant && vm.hasSearchPermission()) vm.startSearch()
            searchAfterGrant = false
        }
    private val enableLauncher =
        registerForActivityResult(ActivityResultContracts.StartActivityForResult()) { vm.retry() }

    override fun onCreate(savedInstanceState: Bundle?) {
        enableEdgeToEdge(
            statusBarStyle = SystemBarStyle.dark(Color.TRANSPARENT),
            navigationBarStyle = SystemBarStyle.dark(Color.TRANSPARENT),
        )
        super.onCreate(savedInstanceState)
        lifecycle.addObserver(LifecycleEventObserver { _, event ->
            when (event) {
                Lifecycle.Event.ON_START -> vm.onForeground()
                Lifecycle.Event.ON_STOP -> vm.onBackground()
                else -> {}
            }
        })
        setContent { BtFmTheme { BtFmApp(vm, this) } }
    }

    override fun requestPermissions() {
        permissionLauncher.launch(TransmitterViewModel.permissions())
    }

    override fun enableBluetooth() {
        try {
            enableLauncher.launch(Intent(BluetoothAdapter.ACTION_REQUEST_ENABLE))
        } catch (e: SecurityException) {
            requestPermissions()
        }
    }

    override fun search() {
        if (vm.hasSearchPermission()) {
            vm.startSearch()
        } else {
            searchAfterGrant = true
            requestPermissions()
        }
    }
}
