// SPDX-License-Identifier: GPL-2.0-or-later
// Headless tests of the on-screen controller (TouchLayout, TouchSettings); the size and editor cases follow
// tests/test_touch_overlay_size.py of https://github.com/eladharels/uncharted_android.
// Run by AndroidDiagnosticsTests.
package io.github.sonsofspartapc;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;

final class TouchControlsTests {
    private TouchControlsTests() {}

    private static void check(boolean ok, String what) {
        AndroidDiagnosticsTests.check(ok, "touch: " + what);
    }

    private static boolean near(float a, float b) {
        return Math.abs(a - b) < 0.5f;
    }

    private static TouchLayout reference(TouchSettings settings) {
        TouchLayout layout = new TouchLayout(settings);
        layout.viewport(1280, 720, 0, 0, 0, 0);
        return layout;
    }

    static void run(File dir) throws IOException {
        if (!dir.mkdirs()) throw new IOException("cannot create " + dir);
        multitouch(new File(dir, "none"));
        dpadAndButtons(new File(dir, "none"));
        surfaceAndFloatingStick(new File(dir, "none"));
        editing(new File(dir, "edit/controls.properties"));
        persistence(dir);
        screens(new File(dir, "none"));
        rightStick(new File(dir, "none"));
        twoSticks(new File(dir, "none"));
        migration(dir);
        onScreenController(dir);
        settingsButton(dir);
        controllerPrompts(dir);
        immersiveBars();
        safeArea();
    }

    private static void safeArea() {
        SafeArea square = SafeArea.of(0, 0, 0, 0, new int[] {0, 0, 0, 0});
        check(square.equals(new SafeArea(0, 0, 0, 0)), "a square screen without a cutout has no safe-area insets");
        SafeArea notch = SafeArea.of(96, 0, 0, 0, new int[] {0, 0, 0, 0});
        check(notch.left == 96 && notch.top == 0 && notch.right == 0, "a landscape cutout insets only its own side");
        SafeArea rounded = SafeArea.of(0, 0, 0, 0, new int[] {100, 100, 100, 100});
        check(rounded.left == 30 && rounded.top == 30 && rounded.right == 30 && rounded.bottom == 30,
                "rounded corners inset each side by 30% of the radius");
        SafeArea both = SafeArea.of(110, 0, 0, 0, new int[] {101, 0, 0, 40});
        check(both.left == 110 && both.top == 31 && both.right == 0 && both.bottom == 12,
                "a side takes the larger of its cutout and its corners, rounded up");
        check(new SafeArea(-5, 0, 0, 0).left == 0, "negative insets are clamped");
    }

    private static void multitouch(File file) {
        TouchLayout layout = reference(TouchSettings.load(file));
        check("leftstick".equals(layout.down(1, 320, 612)), "a finger on the left stick owns it");
        TouchLayout.Pad pad = layout.pad();
        check(pad.lx == 128 && pad.ly == 128 && pad.rx == -1 && pad.ry == -1, "a centred stick is 128, an untouched one inactive");
        layout.move(1, 376, 612);
        check("cross".equals(layout.down(2, 1120, 545)), "a second finger takes a button");
        pad = layout.pad();
        check(pad.lx == 255 && pad.ly == 128 && pad.buttons == TouchLayout.CROSS, "movement and attack at the same time");
        layout.move(1, 292, 612);
        check(layout.pad().lx == 64, "half a deflection is half the axis");
        layout.move(1, 0, 2000);
        pad = layout.pad();
        check(pad.lx == 0 && pad.ly == 255, "deflection is clamped to the axis range");
        check("cross".equals(layout.up(2)), "lifting reports what the finger owned");
        pad = layout.pad();
        check(pad.buttons == 0 && pad.lx == 0, "one finger lifting leaves the other held");
        layout.down(3, 960, 612);
        layout.move(3, 960, 556);
        pad = layout.pad();
        check(pad.rx == 128 && pad.ry == 0 && pad.lx == 0, "both sticks work together");
        check(layout.release(), "releasing reports fingers that were still held");
        check(!layout.release(), "and nothing once they are gone, so a new first finger is never a stale lift");
        pad = layout.pad();
        check(pad.buttons == 0 && pad.lx == -1 && pad.rx == -1 && pad.l2 == 0 && pad.touchpad == 0 && layout.owner(1) == null,
                "cancelling releases every finger");
        layout.move(1, 376, 612);
        check(layout.pad().lx == -1 && layout.up(1) == null, "a cancelled finger stays released");
        check(TouchLayout.axis(-1) == 0 && TouchLayout.axis(0) == 128 && TouchLayout.axis(1) == 255, "axis bytes");
    }

    private static void dpadAndButtons(File file) {
        TouchLayout layout = reference(TouchSettings.load(file));
        check(TouchLayout.DPAD.equals(layout.down(1, 190, 435)), "the D-pad is one hit area");
        check(layout.pad().buttons == (TouchLayout.UP | TouchLayout.RIGHT), "diagonal D-pad presses both directions");
        layout.move(1, 100, 465);
        check(layout.pad().buttons == TouchLayout.LEFT, "sliding changes the direction");
        layout.move(1, 160, 465);
        check(layout.pad().buttons == 0, "the D-pad centre is neutral");
        layout.release();
        layout.down(1, 87, 105);
        layout.down(2, 1193, 105);
        TouchLayout.Pad pad = layout.pad();
        check(pad.buttons == (TouchLayout.L2 | TouchLayout.R2) && pad.l2 == 255 && pad.r2 == 255, "triggers report full travel");
        layout.release();
        layout.down(1, 550, 128);
        check(layout.pad().touchpad == TouchLayout.TOUCHPAD_LEFT && layout.pad().buttons == 0,
                "MENU is the touchpad button, a left-side click like the desktop's Back and a gamepad's Select");
        layout.release();
        layout.down(1, 730, 128);
        check(layout.pad().buttons == TouchLayout.OPTIONS && layout.pad().touchpad == TouchLayout.TOUCHPAD_NONE,
                "START is the Options button");
        layout.release();
        for (String old : new String[] {"share", "touchpad", "options"}) {
            check(!java.util.Arrays.asList(TouchLayout.NAMES).contains(old), old + " is no longer a control");
        }
        float[][] at = {{213, 105}, {1067, 105}, {730, 128}, {420, 614}, {860, 614}, {1120, 405}, {1190, 475}, {1050, 475}};
        int[] bits = {TouchLayout.L1, TouchLayout.R1, TouchLayout.OPTIONS, TouchLayout.L3, TouchLayout.R3,
                TouchLayout.TRIANGLE, TouchLayout.CIRCLE, TouchLayout.SQUARE};
        for (int i = 0; i < at.length; i++) {
            layout.down(1, at[i][0], at[i][1]);
            check(layout.pad().buttons == bits[i], "default button " + i);
            layout.up(1);
        }
    }

    private static void surfaceAndFloatingStick(File file) {
        TouchSettings settings = TouchSettings.load(file);
        TouchLayout layout = reference(settings);
        check(TouchLayout.SURFACE.equals(layout.down(1, 640, 360)), "a miss goes to the game's touch surface");
        TouchLayout.Pad pad = layout.pad();
        check(pad.buttons == 0 && pad.lx == -1 && pad.touchpad == 0, "the surface presses nothing on the controller");
        layout.release();
        check(TouchLayout.MENU.equals(layout.down(1, 640, 46)), "the menu button");
        layout.release();
        layout.showControls(false);
        check(TouchLayout.SURFACE.equals(layout.down(1, 1120, 545)), "hidden controls take no finger");
        check(TouchLayout.MENU.equals(layout.down(2, 640, 46)), "the menu stays reachable while hidden");
        layout.showControls(true);
        check(layout.owner(1) == null, "showing or hiding releases the fingers");

        settings.floatingStick = true;
        check("leftstick".equals(layout.down(1, 450, 300)), "a floating stick appears on the left half");
        check(layout.pad().lx == 128, "it is centred where the finger landed");
        layout.move(1, 506, 300);
        check(layout.pad().lx == 255, "and deflects from there");
        check(TouchLayout.SURFACE.equals(layout.down(2, 450, 220)), "only one finger floats the stick");
        check(TouchLayout.SURFACE.equals(layout.down(3, 840, 300)), "the right half stays the touch surface");
    }

    private static void editing(File file) throws IOException {
        TouchSettings settings = TouchSettings.load(file);
        TouchLayout layout = reference(settings);
        layout.down(1, 1120, 545);
        layout.edit();
        check(layout.editing() && layout.pad().buttons == 0, "entering the editor releases input");
        layout.editDown(1, 777, 30);
        check(layout.selected() == null && layout.size("cross") == 1f, "resize without a selection does nothing");
        check(layout.editDown(1, 1120, 545) == TouchLayout.EditAction.NONE && "cross".equals(layout.selected()),
                "a tap selects a control");
        layout.editMove(2, 900, 500);
        check(near(layout.x("cross"), 1120), "another finger does not drag it");
        layout.editMove(1, 640, 400);
        check(layout.editUp(1), "a finished drag asks to be saved");
        check(near(layout.x("cross"), 640) && near(layout.y("cross"), 400), "the control moved");
        layout.editDown(1, 777, 30);
        check(near(layout.size("cross") * 100, 110), "+ grows the selection by one step");
        layout.editDown(1, 500, 30);
        check(near(layout.size("cross") * 100, 100), "- shrinks it back");
        for (int i = 0; i < 20; i++) layout.editDown(1, 777, 30);
        check(layout.size("cross") == TouchLayout.MAX_SIZE, "size is clamped above");
        for (int i = 0; i < 20; i++) layout.editDown(1, 500, 30);
        check(layout.size("cross") == TouchLayout.MIN_SIZE, "size is clamped below");
        check("cross".equals(layout.hit(640 + 48 * 0.6f - 2, 400)) && layout.hit(640 + 48 * 0.6f + 2, 400) == null,
                "the hit area follows the size");
        layout.editDown(1, 630, 400);
        layout.editMove(1, -500, 5000);
        layout.editUp(1);
        check(near(layout.x("cross"), 36) && near(layout.y("cross"), 684), "a control cannot leave the screen");
        check(layout.editDown(1, 400, 30) == TouchLayout.EditAction.CONFIRM_RESET, "RESET asks first");
        check(layout.editDown(1, 640, 30) == TouchLayout.EditAction.DONE && !layout.editing(), "DONE leaves the editor");
        settings.save();
        TouchLayout reloaded = reference(TouchSettings.load(file));
        check(near(reloaded.x("cross"), 36) && reloaded.size("cross") == TouchLayout.MIN_SIZE, "the layout persists");
        reloaded.resetLayout();
        check(near(reloaded.x("cross"), 1120) && near(reloaded.y("cross"), 545) && reloaded.size("cross") == 1f,
                "reset restores places and sizes");
    }

    private static void persistence(File dir) throws IOException {
        File file = new File(dir, "settings/controls.properties");
        TouchSettings s = TouchSettings.load(file);
        check(s.onScreenController && s.opacity == 0.6f && !s.opacityChosen && s.scale == 1f && !s.floatingStick,
                "defaults");
        s.onScreenController = false;
        s.chooseOpacity(0.5f);
        s.scale = 1.2f;
        s.floatingStick = true;
        s.position("l1", 10, 20);
        s.save();
        s.save();
        s = TouchSettings.load(file);
        check(!s.onScreenController && s.opacity == 0.5f && s.scale == 1.2f && s.floatingStick
                && s.x("l1", 0) == 10 && s.y("l1", 0) == 20, "settings persist");
        s.resetLayout();
        check(s.x("l1", 213) == 213 && !s.onScreenController && s.opacity == 0.6f && !s.opacityChosen,
                "reset clears the layout and restores the default opacity");
        Files.write(file.toPath(), ("defaults_version=2\nmode=sideways\nopacity=9\nscale=NaN\nlayout.s.cross=50\nlayout.x.cross=abc\n")
                .getBytes(StandardCharsets.UTF_8));
        s = TouchSettings.load(file);
        check(s.onScreenController && s.opacity == 1f && s.scale == 1f && s.size("cross") == TouchLayout.MAX_SIZE
                && s.x("cross", 7) == 7, "bad values fall back or are clamped");
    }

    /** The right stick is a plain stick, linear like the left one (no pointer speed scaling). */
    private static void rightStick(File file) {
        TouchSettings settings = TouchSettings.load(file);
        TouchLayout layout = reference(settings);
        layout.down(1, 960, 612);
        layout.move(1, 988, 612);
        TouchLayout.Pad pad = layout.pad();
        check(pad.rx == 191 && pad.ry == 128, "half a deflection is half the axis, as on the left stick");
        layout.move(1, 960, 400);
        check(layout.pad().ry == 0 && layout.pad().rx == 128, "beyond the edge stays at full deflection");
        layout.down(2, 320, 612);
        layout.move(2, 348, 612);
        check(layout.pad().lx == 191, "the left stick is unchanged by the right one");
    }

    private static void twoSticks(File file) {
        TouchSettings settings = TouchSettings.load(file);
        TouchLayout layout = reference(settings);
        layout.down(1, 320, 612);
        layout.down(2, 960, 612);
        TouchLayout.Pad pad = layout.pad();
        check(pad.lx == 128 && pad.ly == 128 && pad.rx == 128 && pad.ry == 128, "two fingers hold both sticks at once");
        layout.move(1, 348, 612);
        pad = layout.pad();
        check(pad.lx == 191 && pad.rx == 128 && pad.ry == 128, "moving the left stick leaves the right one alone");
        layout.move(2, 960, 584);
        layout.move(1, 320, 640);
        pad = layout.pad();
        check(pad.lx == 128 && pad.ly == 191 && pad.rx == 128 && pad.ry == 64, "both sticks move in the same frame, each by its own finger");
        check("leftstick".equals(layout.up(1)), "lifting the left finger reports the left stick");
        pad = layout.pad();
        check(pad.lx == -1 && pad.ly == -1 && pad.rx == 128 && pad.ry == 64, "releasing the left stick keeps the right one deflected");
        check("rightstick".equals(layout.up(2)) && layout.pad().rx == -1 && layout.pad().lx == -1, "releasing the last finger frees both sticks");

        layout = reference(settings);
        layout.down(5, 960, 612);
        layout.down(6, 320, 612);
        layout.move(5, 988, 612);
        pad = layout.pad();
        check(pad.rx == 191 && pad.lx == 128, "the right finger may come first");
        layout.up(5);
        pad = layout.pad();
        check(pad.rx == -1 && pad.ry == -1 && pad.lx == 128 && pad.ly == 128, "releasing the right stick keeps the left one");

        layout = reference(settings);
        layout.down(1, 320, 612);
        layout.down(2, 960, 612);
        check(layout.release() && layout.pad().lx == -1 && layout.pad().rx == -1 && !layout.release(), "a cancel frees both sticks and only once");

        layout = reference(settings);
        layout.down(1, 320, 612);
        layout.move(1, 376, 612);
        layout.up(1);
        check("rightstick".equals(layout.down(1, 960, 612)), "a pointer id may be reused by the other stick");
        pad = layout.pad();
        check(pad.lx == -1 && pad.rx == 128, "a reused pointer id carries nothing of its earlier stick");

        layout = reference(settings);
        layout.down(1, 320, 612);
        layout.down(2, 960, 612);
        layout.down(3, 1120, 545);
        layout.move(1, 376, 612);
        pad = layout.pad();
        check(pad.lx == 255 && pad.rx == 128 && pad.buttons == TouchLayout.CROSS, "a button finger does not disturb either stick");
        layout.up(3);
        pad = layout.pad();
        check(pad.buttons == 0 && pad.lx == 255 && pad.rx == 128, "lifting the button keeps both sticks");
    }

    /** Files saved by earlier versions hold the old defaults as if chosen; they move to the new ones exactly once. */
    private static void migration(File dir) throws IOException {
        File file = new File(dir, "migrate/controls.properties");
        file.getParentFile().mkdirs();
        Files.write(file.toPath(), ("opacity=1.0\nlayout.x.share=11\nlayout.y.touchpad=12\n"
                + "layout.s.options=1.5\nlayout.x.l1=10\nlayout.y.l1=20\n").getBytes(StandardCharsets.UTF_8));
        TouchSettings s = TouchSettings.load(file);
        check(s.opacity == 0.6f, "the untouched version 1 default becomes 60%");
        check(s.x("l1", 0) == 10 && s.y("l1", 0) == 20, "other customised positions are kept");
        check(s.x("share", -1) == -1 && s.y("touchpad", -1) == -1 && s.size("options") == 1f,
                "the obsolete SHARE, TOUCH and OPTIONS entries are dropped");
        s.save();
        s.chooseOpacity(1f);
        s.save();
        s = TouchSettings.load(file);
        check(s.opacity == 1f, "a value chosen after the migration is kept");
        s.chooseOpacity(0.3f);
        s.resetLayout();
        check(s.opacity == 0.6f && !s.opacityChosen, "Reset Layout restores the default opacity");

        Files.write(file.toPath(), "defaults_version=2\nopacity=0.8\n".getBytes(StandardCharsets.UTF_8));
        s = TouchSettings.load(file);
        check(s.opacity == 0.6f && !s.opacityChosen, "version 2's untouched 80% becomes 60%");
        Files.write(file.toPath(), "defaults_version=2\nopacity=0.7\n".getBytes(StandardCharsets.UTF_8));
        s = TouchSettings.load(file);
        check(s.opacity == 0.7f && s.opacityChosen, "a version 2 value other than its default was chosen and stays");
        Files.write(file.toPath(), "opacity=0.8\n".getBytes(StandardCharsets.UTF_8));
        s = TouchSettings.load(file);
        check(s.opacity == 0.8f && s.opacityChosen, "80% saved by version 1, whose default was 100%, was chosen and stays");
        s.save();
        s = TouchSettings.load(file);
        check(s.opacity == 0.8f && s.opacityChosen, "a chosen 80% stays 80% after it is saved again");
        s.chooseOpacity(0.8f);
        s.save();
        String saved = new String(Files.readAllBytes(file.toPath()), StandardCharsets.UTF_8);
        check(saved.contains("opacity_chosen=true") && saved.contains("defaults_version=3"), "a chosen opacity is marked in the file");
        s.resetLayout();
        s.save();
        saved = new String(Files.readAllBytes(file.toPath()), StandardCharsets.UTF_8);
        check(!saved.contains("opacity_chosen") && TouchSettings.load(file).opacity == 0.6f, "Reset Layout forgets the choice");
        Files.write(file.toPath(), "defaults_version=3\nopacity=0.6\n".getBytes(StandardCharsets.UTF_8));
        check(!TouchSettings.load(file).opacityChosen, "the current default is not a choice");
        Files.write(file.toPath(), "floating_stick=false\n".getBytes(StandardCharsets.UTF_8));
        s = TouchSettings.load(file);
        check(s.opacity == 0.6f && !s.opacityChosen, "an old file without an opacity takes the default, not a choice");
    }

    /** Off or On, and On unless the player turned it off; the removed Auto hid it whenever a gamepad was connected. */
    private static void onScreenController(File dir) throws IOException {
        File file = new File(dir, "mode/controls.properties");
        check(TouchSettings.load(file).onScreenController, "a new installation has the on-screen controller On");
        file.getParentFile().mkdirs();
        String[] on = {"opacity=0.5\n", "mode=\n", "mode=sideways\n", "mode=OFF\n", "mode=2\n", "mode=on\n", "mode=auto\n",
            "# Set from the launcher\nmode = on\n"};
        for (String text : on) {
            Files.write(file.toPath(), text.getBytes(StandardCharsets.UTF_8));
            TouchSettings s = TouchSettings.load(file);
            check(s.onScreenController && s.upgradedFromAuto == text.equals("mode=auto\n"), "On for " + text.trim());
        }
        for (String text : new String[] {"mode=off\n", "# Set from the launcher\nmode = off\n"}) {
            Files.write(file.toPath(), text.getBytes(StandardCharsets.UTF_8));
            TouchSettings s = TouchSettings.load(file);
            check(!s.onScreenController && !s.upgradedFromAuto, "Off stays Off for " + text.trim());
            s.save();
            check(!TouchSettings.load(file).onScreenController, "Off persists");
        }

        Files.write(file.toPath(), ("defaults_version=3\nmode=auto\nopacity=0.7\nopacity_chosen=true\nscale=1.2\n"
                + "layout.x.l1=10.0\n").getBytes(StandardCharsets.UTF_8));
        TouchSettings.load(file).save();
        String upgraded = new String(Files.readAllBytes(file.toPath()), StandardCharsets.UTF_8);
        check(upgraded.contains("mode=on") && !upgraded.contains("auto"), "saving replaces Auto with On");
        TouchSettings s = TouchSettings.load(file);
        check(s.onScreenController && !s.upgradedFromAuto, "Auto is upgraded once");
        check(s.opacity == 0.7f && s.opacityChosen && s.scale == 1.2f && s.x("l1", 0) == 10, "the upgrade keeps every other setting");

        s.scale = 1f;
        TouchLayout layout = reference(s);
        layout.showControls(s.onScreenController);
        layout.down(1, 1120, 545);
        check(layout.pad().buttons == TouchLayout.CROSS, "On takes the on-screen Cross");
        s.onScreenController = false;
        layout.showControls(s.onScreenController);
        check(layout.pad().buttons == 0 && layout.owner(1) == null, "turning Off releases what was held");
        check(TouchLayout.SURFACE.equals(layout.down(2, 1120, 545)) && layout.pad().buttons == 0,
                "Off leaves that finger to the game's touch surface");
        check(TouchLayout.MENU.equals(layout.down(3, 640, 46)), "the menu stays reachable");
        layout.release();
        s.onScreenController = true;
        layout.showControls(s.onScreenController);
        layout.down(1, 1120, 545);
        check(layout.pad().buttons == TouchLayout.CROSS, "and On takes it again");
    }

    /** DCP-LH2J25: the menu button is On unless the player turned it off, and Off leaves no touch area behind. */
    /** The on-screen controller shows the symbols of the launcher's Controller prompts; the buttons it sends do not change. */
    private static void controllerPrompts(File dir) throws IOException {
        File files = new File(dir, "prompts-files");
        File ini = AndroidText.settingsFile(files);
        check(ini.getPath().endsWith("game" + File.separator + "user" + File.separator + "sons_of_sparta.ini"),
                "the prompts come from the launcher's own settings file");
        check(ControllerPrompts.of(files) == ControllerPrompts.PLAYSTATION, "no settings file is PlayStation");
        check(ControllerPrompts.KEY.equals("controller_prompts"), "the launcher's own key is the only source");
        ini.getParentFile().mkdirs();
        String[] playstation = {"", "controller_prompts = automatic\n", "controller_prompts = playstation\n",
            "controller_prompts = Xbox\n", "controller_prompts =\n", "xbox_prompts = xbox\n"};
        for (String text : playstation) {
            Files.write(ini.toPath(), text.getBytes(StandardCharsets.UTF_8));
            check(ControllerPrompts.of(files) == ControllerPrompts.PLAYSTATION, "PlayStation for " + text.trim());
        }
        for (String text : new String[] {"controller_prompts = xbox\n", "launcher_language = english\ncontroller_prompts=xbox\r\n"}) {
            Files.write(ini.toPath(), text.getBytes(StandardCharsets.UTF_8));
            check(ControllerPrompts.of(files) == ControllerPrompts.XBOX, "Xbox for " + text.trim());
        }
        Files.write(ini.toPath(), "controller_prompts = playstation\n".getBytes(StandardCharsets.UTF_8));
        check(ControllerPrompts.of(files) == ControllerPrompts.PLAYSTATION, "a changed setting applies on the next read");

        String[][] playstationLabels = {{"cross", "×"}, {"circle", "○"}, {"square", "□"}, {"triangle", "△"}, {"l1", "L1"},
            {"r1", "R1"}, {"l2", "L2"}, {"r2", "R2"}, {"l3", "L3"}, {"r3", "R3"}, {"start", "START"}, {"padmenu", "MENU"},
            {"up", "▲"}, {"left", "◀"}, {"right", "▶"}, {"down", "▼"}};
        String[] xboxLabels = {"A", "B", "X", "Y", "LB", "RB", "LT", "RT", "LS", "RS", "MENU", "VIEW", "▲", "◀", "▶", "▼"};
        int[] playstationAccents = {0xff88aaff, 0xffe38288, 0xffd6a0ce, 0xff83cdaa};
        int[] xboxAccents = {0xff6fcf4a, 0xffe5524b, 0xff4a8fe8, 0xffeccb3a};
        for (int i = 0; i < playstationLabels.length; i++) {
            String control = playstationLabels[i][0];
            check(ControllerPrompts.PLAYSTATION.label(control).equals(playstationLabels[i][1]), "PlayStation label of " + control);
            check(ControllerPrompts.XBOX.label(control).equals(xboxLabels[i]), "Xbox label of " + control);
            if (i < 4) {
                check(ControllerPrompts.PLAYSTATION.accent(control) == playstationAccents[i], "PlayStation colour of " + control);
                check(ControllerPrompts.XBOX.accent(control) == xboxAccents[i], "Xbox colour of " + control);
                check((ControllerPrompts.XBOX.accent(control) >>> 24) == 0xff, "Xbox colour of " + control
                        + " is opaque, so the opacity setting scales it");
            }
        }
        for (String name : TouchLayout.NAMES) {
            if (name.endsWith("stick")) continue;
            check(ControllerPrompts.XBOX.label(name).length() <= 4 && ControllerPrompts.PLAYSTATION.label(name).length() <= 5,
                    "the label of " + name + " fits its button");
        }

        int[] bits = {TouchLayout.CROSS, TouchLayout.CIRCLE, TouchLayout.SQUARE, TouchLayout.TRIANGLE, TouchLayout.L1,
            TouchLayout.R1, TouchLayout.L2, TouchLayout.R2, TouchLayout.L3, TouchLayout.R3, TouchLayout.OPTIONS, 0};
        for (int[] screen : new int[][] {{1280, 720}, {720, 1280}}) {
            TouchLayout layout = new TouchLayout(TouchSettings.load(new File(dir, "none")));
            layout.viewport(screen[0], screen[1], 0, 0, 0, 0);
            for (int i = 0; i < bits.length; i++) {
                String name = playstationLabels[i][0];
                layout.release();
                layout.down(1, layout.originX() + layout.x(name) * layout.unit(), layout.originY() + layout.y(name) * layout.unit());
                TouchLayout.Pad pad = layout.pad();
                check(pad.buttons == bits[i], name + " sends its own button at " + screen[0] + "x" + screen[1]);
                check(name.equals("padmenu") == (pad.touchpad == TouchLayout.TOUCHPAD_LEFT),
                        name + " touchpad click at " + screen[0] + "x" + screen[1]);
            }
            layout.release();
        }

        File settings = new File(dir, "prompts-settings/controls.properties");
        settings.getParentFile().mkdirs();
        TouchSettings saved = TouchSettings.load(settings);
        saved.settingsButton = false;
        saved.onScreenController = false;
        saved.save();
        check(!new String(Files.readAllBytes(settings.toPath()), StandardCharsets.UTF_8).contains("prompt"),
                "the touch settings file holds no second prompts setting");
        Files.write(ini.toPath(), "controller_prompts = xbox\n".getBytes(StandardCharsets.UTF_8));
        TouchSettings again = TouchSettings.load(settings);
        check(ControllerPrompts.of(files) == ControllerPrompts.XBOX && !again.settingsButton && !again.onScreenController,
                "the style does not depend on the settings button or the on-screen controller switch");
        check(ControllerPrompts.XBOX.family.equals("Xbox") && ControllerPrompts.PLAYSTATION.family.equals("PlayStation"),
                "the overlay is described by its style");
        check(AndroidText.PORTUGUESE_BRAZIL.t("On-screen Xbox controller").equals("Controle Xbox na tela"),
                "the Xbox description is translated");
    }

    private static void settingsButton(File dir) throws IOException {
        File file = new File(dir, "settings-button/controls.properties");
        check(TouchSettings.load(file).settingsButton, "a new installation shows the settings button");
        file.getParentFile().mkdirs();
        String[] on = {"opacity=0.5\n", "settings_button=\n", "settings_button=sideways\n", "settings_button=OFF\n",
            "settings_button=on\n", "mode=off\n", "# Set from the launcher\nsettings_button = on\n"};
        for (String text : on) {
            Files.write(file.toPath(), text.getBytes(StandardCharsets.UTF_8));
            check(TouchSettings.load(file).settingsButton, "On for " + text.trim());
        }
        for (String text : new String[] {"settings_button=off\n", "# Set from the launcher\nsettings_button = off\n"}) {
            Files.write(file.toPath(), text.getBytes(StandardCharsets.UTF_8));
            TouchSettings s = TouchSettings.load(file);
            check(!s.settingsButton && s.onScreenController, "Off stays Off for " + text.trim() + ", the controller untouched");
            s.save();
            check(!TouchSettings.load(file).settingsButton, "Off persists");
        }

        Files.write(file.toPath(), ("defaults_version=3\nmode=off\nsettings_button=off\nopacity=0.7\nopacity_chosen=true\n"
                + "layout.x.l1=10.0\n").getBytes(StandardCharsets.UTF_8));
        TouchSettings s = TouchSettings.load(file);
        check(!s.onScreenController && !s.settingsButton, "each switch has its own key");
        s.settingsButton = true;
        s.save();
        s = TouchSettings.load(file);
        check(!s.onScreenController && s.settingsButton && s.opacity == 0.7f && s.x("l1", 0) == 10,
                "changing one switch keeps the other and every other setting");
        s.onScreenController = true;
        s.settingsButton = false;
        s.save();
        s = TouchSettings.load(file);
        check(s.onScreenController && !s.settingsButton, "the pair persists in either order");
        s.resetLayout();
        check(!s.settingsButton, "Reset controller layout does not bring the button back");

        int[][] screens = {{1280, 720}, {2400, 1080}, {1920, 1200}, {1080, 2400}, {1200, 1920}};
        for (int[] size : screens) {
            for (boolean controller : new boolean[] {true, false}) {
                TouchSettings t = TouchSettings.load(new File(dir, "none"));
                TouchLayout layout = new TouchLayout(t);
                layout.viewport(size[0], size[1], 0, 0, 0, 0);
                layout.showControls(controller);
                String where = size[0] + "x" + size[1] + (controller ? " with" : " without") + " the controller";
                float x = layout.menuX() * layout.unit(), y = TouchLayout.MENU_Y * layout.unit();
                check(layout.menuButtonShown() && TouchLayout.MENU.equals(layout.down(1, x, y)), "the button takes a finger on " + where);
                layout.showMenuButton(false);
                check(layout.owner(1) == null && !layout.menuButtonShown(), "hiding it releases a finger that held it, on " + where);
                check(TouchLayout.SURFACE.equals(layout.down(1, x, y)) && layout.pad().buttons == 0,
                        "hidden, its place is the game's touch surface on " + where);
                check(TouchLayout.SURFACE.equals(layout.up(1)), "and lifting there never opens the menu on " + where);
                layout.showMenuButton(true);
                check(TouchLayout.MENU.equals(layout.down(1, x, y)), "showing it again restores the touch area on " + where);
                layout.release();
            }
        }

        TouchSettings t = TouchSettings.load(new File(dir, "none"));
        TouchLayout layout = reference(t);
        layout.showMenuButton(false);
        layout.down(1, 1120, 545);
        check(layout.pad().buttons == TouchLayout.CROSS, "the on-screen controller does not depend on the button");
        layout.release();
        layout.showControls(false);
        check(TouchLayout.SURFACE.equals(layout.down(1, 1120, 545)) && TouchLayout.SURFACE.equals(layout.down(2, 640, 46)),
                "with both Off the whole screen is the touch surface");
        layout.release();
        layout.showControls(true);
        layout.edit();
        check(layout.editDown(1, 640, 30) == TouchLayout.EditAction.DONE && !layout.editing(),
                "the layout editor still ends with DONE while the button is hidden");
    }

    /** DCP-LH2J25: the system bars are hidden again at each event that can bring them back, and only then. */
    private static void immersiveBars() {
        ImmersiveBars bars = new ImmersiveBars();
        check(bars.hide(ImmersiveBars.Event.CREATE), "the bars are hidden when the screen is created");
        for (ImmersiveBars.Event e : new ImmersiveBars.Event[] {ImmersiveBars.Event.SURFACE, ImmersiveBars.Event.RESUME,
            ImmersiveBars.Event.ORIENTATION, ImmersiveBars.Event.CONTROLLER}) {
            check(!bars.hide(e), e + " before the window has focus asks for nothing the system would take");
        }
        check(bars.hide(ImmersiveBars.Event.FOCUS_GAINED), "focus arriving hides them");
        for (ImmersiveBars.Event e : new ImmersiveBars.Event[] {ImmersiveBars.Event.SURFACE, ImmersiveBars.Event.RESUME,
            ImmersiveBars.Event.ORIENTATION, ImmersiveBars.Event.CONTROLLER}) {
            check(bars.hide(e), e + " hides them again");
        }
        check(bars.insets(false) == 0, "no bar, nothing to watch");
        check(bars.insets(true) == ImmersiveBars.REVEAL_LIMIT_MS && bars.insets(true) == 0, "a visible bar is looked at once");
        check(!bars.recheck(false) && bars.stayedVisible() == 0, "a bar the swipe showed and the system hid is left alone");
        check(bars.insets(true) == ImmersiveBars.REVEAL_LIMIT_MS, "and the next appearance is watched again");
        check(bars.recheck(true) && bars.stayedVisible() == 1, "a bar still visible after the limit is hidden and counted");

        check(!bars.hide(ImmersiveBars.Event.FOCUS_LOST), "a dialog or another app taking focus asks for nothing");
        check(bars.insets(true) == 0, "its bars are not fought while it has focus");
        check(!bars.hide(ImmersiveBars.Event.RESUME) && !bars.hide(ImmersiveBars.Event.SURFACE),
                "the background or a surface change without focus waits for the focus");
        check(bars.hide(ImmersiveBars.Event.FOCUS_GAINED), "the dialog closing or the app returning hides them");

        ImmersiveBars lost = new ImmersiveBars();
        lost.hide(ImmersiveBars.Event.FOCUS_GAINED);
        check(lost.insets(true) == ImmersiveBars.REVEAL_LIMIT_MS, "a look is waiting");
        lost.hide(ImmersiveBars.Event.FOCUS_LOST);
        check(!lost.recheck(true) && lost.stayedVisible() == 0, "a look that finds the focus gone hides nothing");
        check(lost.hide(ImmersiveBars.Event.FOCUS_GAINED) && lost.insets(true) == ImmersiveBars.REVEAL_LIMIT_MS,
                "and the watch is free again afterwards");
    }

    private static void screens(File file) {
        TouchSettings settings = TouchSettings.load(file);
        TouchLayout layout = new TouchLayout(settings);
        layout.viewport(2400, 1080, 0, 0, 0, 0);
        check(near(layout.x("leftstick"), 320) && near(layout.width() - layout.x("cross"), 160)
                && near((layout.x("padmenu") + layout.x("start")) / 2, layout.width() / 2), "20:9 keeps each group at its edge");
        layout.viewport(2400, 1080, 100, 0, 0, 0);
        check("leftstick".equals(layout.down(1, 100 + 320 * layout.unit(), 612 * layout.unit())),
                "a display cutout shifts the controls clear of it");
        layout.release();
        layout.viewport(2048, 1536, 0, 0, 0, 0);
        check(near(layout.height() - layout.y("cross"), 175) && near(layout.y("l1"), 105),
                "4:3 keeps the face buttons at the bottom and the shoulders at the top");
        int[][] sizes = {{1280, 720}, {1600, 720}, {2340, 1080}, {2400, 1080}, {1920, 1200}, {2000, 1200}, {2048, 1536}};
        float[] scales = {TouchSettings.MIN_SCALE, 1f, TouchSettings.MAX_SCALE};
        for (int[] size : sizes) {
            for (float scale : scales) {
                settings.scale = scale;
                layout.viewport(size[0], size[1], 0, 0, 0, 0);
                String where = size[0] + "x" + size[1] + " at " + scale;
                for (String name : TouchLayout.NAMES) {
                    float x = layout.x(name), y = layout.y(name);
                    boolean arrow = name.equals("up") || name.equals("down") || name.equals("left") || name.equals("right");
                    String hit = layout.hit(x, y);
                    check((arrow ? TouchLayout.DPAD : name).equals(hit), name + " is reachable on " + where + ", hit " + hit);
                    check(x > 0 && x < layout.width() && y > 0 && y < layout.height(), name + " is on screen on " + where);
                }
                check(TouchLayout.MENU.equals(layout.down(1, layout.menuX() * layout.unit(),
                        TouchLayout.MENU_Y * layout.unit())), "the menu is reachable on " + where);
                layout.release();
            }
        }
    }
}
