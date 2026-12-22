// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.sonsofspartapc;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;

/**
 * What the on-screen controller's buttons show: the launcher's Controller prompts setting (controller_prompts in
 * sons_of_sparta.ini). Automatic follows the controller kind, and Android never reports an Xbox pad (sos_pad_kind.h), so
 * the game shows Xbox symbols only for the Xbox style.
 */
enum ControllerPrompts {
    PLAYSTATION("playstation", "PlayStation", "On-screen PlayStation controller"),
    XBOX("xbox", "Xbox", "On-screen Xbox controller");

    static final String KEY = "controller_prompts";
    final String key;
    final String family;
    final String description; // the overlay's accessibility text, an AndroidText row

    ControllerPrompts(String key, String family, String description) {
        this.key = key;
        this.family = family;
        this.description = description;
    }

    /** The setting in sons_of_sparta.ini text; PlayStation for Automatic, PlayStation and anything else. */
    static ControllerPrompts fromSettings(String ini) {
        return XBOX.key.equals(AndroidText.value(ini, KEY)) ? XBOX : PLAYSTATION;
    }

    /** From the launcher's settings file (AndroidText.settingsFile); PlayStation without one. */
    static ControllerPrompts of(File filesDir) {
        try {
            return fromSettings(new String(Files.readAllBytes(AndroidText.settingsFile(filesDir).toPath()),
                    StandardCharsets.UTF_8));
        } catch (IOException | RuntimeException e) {
            return PLAYSTATION;
        }
    }

    /** The text on a control of TouchLayout.NAMES; the D-pad, whose arrows are the same in both. */
    String label(String control) {
        boolean xbox = this == XBOX;
        switch (control) {
            case "cross": return xbox ? "A" : "×";
            case "circle": return xbox ? "B" : "○";
            case "square": return xbox ? "X" : "□";
            case "triangle": return xbox ? "Y" : "△";
            case "l1": return xbox ? "LB" : "L1";
            case "r1": return xbox ? "RB" : "R1";
            case "l2": return xbox ? "LT" : "L2";
            case "r2": return xbox ? "RT" : "R2";
            case "l3": return xbox ? "LS" : "L3";
            case "r3": return xbox ? "RS" : "R3";
            case "start": return xbox ? "MENU" : "START";
            case "padmenu": return xbox ? "VIEW" : "MENU";
            case "up": return "▲";
            case "left": return "◀";
            case "right": return "▶";
            case "down": return "▼";
            default: return "";
        }
    }

    /** The outline and label colour of a circular control, before the opacity setting. */
    int accent(String control) {
        if (this == XBOX) {
            switch (control) {
                case "cross": return 0xff6fcf4a;
                case "circle": return 0xffe5524b;
                case "square": return 0xff4a8fe8;
                case "triangle": return 0xffeccb3a;
                default: break;
            }
        } else {
            switch (control) {
                case "cross": return 0xff88aaff;
                case "circle": return 0xffe38288;
                case "square": return 0xffd6a0ce;
                case "triangle": return 0xff83cdaa;
                default: break;
            }
        }
        return control.equals("l3") || control.equals("r3") ? 0xffa0aec0 : 0xffc6ad76;
    }
}
