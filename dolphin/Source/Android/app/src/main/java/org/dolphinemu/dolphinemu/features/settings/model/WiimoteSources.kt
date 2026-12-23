// SPDX-License-Identifier: GPL-2.0-or-later

package org.dolphinemu.dolphinemu.features.settings.model

/** Wii Remote source values (Core's WiimoteSource). Metroid is PrimeHack's emulated remote. */
object WiimoteSources {
    const val EMULATED = 1
    const val METROID = 3

    /** Both Emulated and Metroid are emulated remotes with mappable controls and an overlay. */
    fun isEmulated(value: Int) = value == EMULATED || value == METROID
}
