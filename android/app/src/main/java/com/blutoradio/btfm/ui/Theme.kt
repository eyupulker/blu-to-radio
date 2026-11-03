package com.blutoradio.btfm.ui

import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Typography
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.Font
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.sp
import com.blutoradio.btfm.R

/**
 * Two lit colours with fixed meanings:
 *  - Vfd (the display's blue-green glow): what the transmitter is doing right now.
 *  - Needle (tuning-needle orange): what your hand is on, i.e. active controls.
 * Everything else is the car's dashboard at night.
 */
object Palette {
    val Asphalt = Color(0xFF13161B) // background
    val Console = Color(0xFF1B1F26) // raised surfaces
    val Bezel = Color(0xFF2B313B) // lines, idle tracks
    val Glass = Color(0xFF06100E) // the display window
    val Vfd = Color(0xFF7CF5DC)
    val VfdGhost = Color(0x147CF5DC) // unlit segments, as on a real display
    val Needle = Color(0xFFFF6B3D)
    val Paper = Color(0xFFECE7DF) // text
    val Dust = Color(0xFF8D94A1) // secondary text
    val Warn = Color(0xFFF2C14E)
}

// Barlow: a grotesk drawn from California highway signs.
val Barlow = FontFamily(
    Font(R.font.barlow_regular, FontWeight.Normal),
    Font(R.font.barlow_medium, FontWeight.Medium),
    Font(R.font.barlow_semibold, FontWeight.SemiBold),
)
val BarlowCondensed = FontFamily(
    Font(R.font.barlow_semicondensed_medium, FontWeight.Medium),
    Font(R.font.barlow_semicondensed_semibold, FontWeight.SemiBold),
)

object Type {
    val screenTitle = TextStyle(fontFamily = Barlow, fontWeight = FontWeight.SemiBold, fontSize = 26.sp, lineHeight = 30.sp)
    val section = TextStyle(fontFamily = Barlow, fontWeight = FontWeight.SemiBold, fontSize = 20.sp, lineHeight = 26.sp)
    val rowTitle = TextStyle(fontFamily = Barlow, fontWeight = FontWeight.Medium, fontSize = 17.sp, lineHeight = 22.sp)
    val body = TextStyle(fontFamily = Barlow, fontWeight = FontWeight.Normal, fontSize = 15.sp, lineHeight = 21.sp)
    val small = TextStyle(fontFamily = Barlow, fontWeight = FontWeight.Normal, fontSize = 13.sp, lineHeight = 17.sp)
    val readout = TextStyle(fontFamily = BarlowCondensed, fontWeight = FontWeight.SemiBold, fontSize = 17.sp, lineHeight = 20.sp)
    val bigReadout = TextStyle(fontFamily = BarlowCondensed, fontWeight = FontWeight.Medium, fontSize = 28.sp, lineHeight = 32.sp)
    val annunciator = TextStyle(fontFamily = BarlowCondensed, fontWeight = FontWeight.SemiBold, fontSize = 12.sp, letterSpacing = 1.sp)
}

@Composable
fun BtFmTheme(content: @Composable () -> Unit) {
    MaterialTheme(
        colorScheme = darkColorScheme(
            primary = Palette.Needle,
            onPrimary = Palette.Asphalt,
            secondary = Palette.Vfd,
            onSecondary = Palette.Asphalt,
            background = Palette.Asphalt,
            onBackground = Palette.Paper,
            surface = Palette.Asphalt,
            onSurface = Palette.Paper,
            surfaceVariant = Palette.Console,
            onSurfaceVariant = Palette.Dust,
            surfaceContainer = Palette.Console,
            surfaceContainerHigh = Palette.Console,
            outline = Palette.Bezel,
            outlineVariant = Palette.Bezel,
            error = Palette.Warn,
        ),
        typography = Typography(
            bodyLarge = Type.body,
            bodyMedium = Type.body,
            bodySmall = Type.small,
            titleMedium = Type.rowTitle,
            labelLarge = Type.rowTitle.copy(fontSize = 15.sp),
        ),
        content = content,
    )
}
