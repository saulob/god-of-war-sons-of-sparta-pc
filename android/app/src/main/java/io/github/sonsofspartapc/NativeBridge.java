// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.sonsofspartapc;

import android.view.Surface;

/**
 * The JNI surface of libsos_android.so (android/native/jni_bridge.cpp); used only in the ":native" worker process and
 * the ":launcher" process of LauncherActivity.
 */
final class NativeBridge {
    private static String loadError;

    static {
        // Native text resolves "system" over the same locale as the Java screens (android_locale.h).
        try {
            android.system.Os.setenv("SOS_SYSTEM_LOCALE", java.util.Locale.getDefault().toLanguageTag(), true);
        } catch (android.system.ErrnoException | RuntimeException e) {
            // the system properties stay the fallback
        }
        try {
            System.loadLibrary("sos_android");
        } catch (UnsatisfiedLinkError e) {
            loadError = e.getMessage() == null ? "UnsatisfiedLinkError" : e.getMessage();
        }
    }

    private NativeBridge() {}

    /** Null when the native library loaded; otherwise why it did not. */
    static String loadError() {
        return loadError;
    }

    /** Appends the native log to the launcher's session log file and installs fault logging (once); returns the path. */
    static native String nativeInit(String logFile);
    static native void nativeLog(String text);
    static native String nativeBuildInfo();
    /** The build fingerprint compiled into the library; BuildConfig.SOS_BUILD_FINGERPRINT when both come from one build. */
    static native String nativeBuildFingerprint();
    static native String nativeDeviceReport(String storageDir);
    /** Initializes the guest CPU backend (FEXCore on arm64) and returns its status line. */
    static native String nativeCpuStatus();
    /** Runs the synthetic x86-64 self-tests on the calling thread. */
    static native String nativeRunSelfTest();
    /** {verdict, full report}. */
    static native String[] nativeVulkanProbe();
    /** The guest memory manager (src/runtime_memory.c) through the game's memory imports; guest code touches the memory. */
    static native String nativeMemorySelfTest();
    /**
     * This process's Vulkan driver (VulkanDriverStore); before any Vulkan use. The reason of the choice, prefixed with
     * "NOT APPLIED: " when the process already loaded a driver from another selection. Under Automatic a non-empty
     * {@code recommendation} says why {@code extra} is recommended for this device (DriverRecommendation).
     * {@code memoryMode} is the player's "sysmem" or "gmem", empty for Automatic.
     */
    static native String nativeVulkanDriver(String request, String hookDir, String healthDir, String blocked,
            String[] bundled, String[] legacy, String[] custom, String[] extra, String recommendation, String memoryMode);
    static native String nativeVulkanDriverReport();
    /** The Adreno model (830) from the KGSL chip id, else from the GPU name the app kept in {@code healthDir}; 0 if unknown. */
    static native int nativeAdrenoModel(String healthDir);
    /** key=value lines naming the driver this process loads or loaded (vulkan_driver.h). */
    static native String nativeVulkanDriverIdentity();
    /** A gamepad key of an input device; true when it maps to a PS4 button. */
    static native boolean nativePadKey(int device, int keyCode, boolean down);
    static native void nativePadAxes(int device, float lx, float ly, float rx, float ry, float l2, float r2, float hatX,
            float hatY);
    /** The connected gamepads: device ids, stable identities (0: unknown) and Android controller numbers (0: none). */
    static native void nativePadDevices(int[] ids, long[] identities, int[] numbers);
    /**
     * Player 1-4's last vibration with Controller Rumble on: large motor << 8 | small motor, a call count in bits
     * 16-30.
     */
    static native int nativePadRumble(int player);
    /** The input device id of player 1-4's gamepad, -1 without one. */
    static native int nativePadDevice(int player);
    /**
     * The on-screen controller's state, kept apart from the gamepad's: buttons are PS4 bits, touchpad 0 (none), 1 (left
     * click) or 2 (right click), a stick axis is -1 while no finger holds that stick.
     */
    static native void nativePadVirtual(int buttons, int touchpad, int lx, int ly, int rx, int ry, int l2, int r2);
    /** Whether on-screen controls stand for player 1's controller. */
    static native void nativePadVirtualEnabled(boolean enabled);
    static final int TOUCH_DOWN = 0;
    static final int TOUCH_MOVE = 1;
    static final int TOUCH_UP = 2;
    static final int TOUCH_CANCEL = 3;
    static final int TOUCH_CANCEL_ALL = 4;
    /** A finger on the game picture, as the PS4 touchpad; x and y are fractions of the surface. */
    static native void nativePadTouch(int action, int finger, float x, float y, long timeNs);
    /** Releases everything held: the on-screen controls, the touch surface and the gamepad. */
    static native void nativePadRelease();
    static native void nativeGameInputFocus(boolean focused);
    static native String nativeGameCheck(String gameDir);
    /** The loader's steps up to the entry point on the installed build; never executes game code. */
    static native String nativeGameLoadCheck(String gameDir);
    static native String nativeGameBoot(String gameDir);
    /** From any thread: asks a running game boot to stop cooperatively. */
    static native void nativeCancelGameBoot();
    /** True while the game may be writing a save; the process must not end before it finishes. */
    static native boolean nativeGameSaveBusy();
    /** The game screen is stopped (true) or started again; an offline game waits in the background, an online one keeps running. */
    static native void nativeGameBackground(boolean background);
    /** True once the title menu's Exit Game ended the boot; the game screen then returns to the launcher. */
    static native boolean nativeGameExitRequested();
    /** True when the game had stopped presenting frames before Exit Game was chosen. */
    static native boolean nativeGameExitFrozen();
    /** True from the moment a running boot began to stop, whoever asked for it. */
    static native boolean nativeGameStopping();
    /** True when the last game boot ended without a fault, an error, a freeze or guest threads left running. */
    static native boolean nativeGameBootClean();
    /** The port's menus (Options, cheats) or one of its dialogs hold the input. */
    static native boolean nativeGameMenuOpen();
    static final int UI_KEY_OPTIONS = 0;
    static final int UI_KEY_BACK = 1;
    /** The desktop's exit shortcut: the game closes after any save in progress, as the title's Exit Game. */
    static final int UI_KEY_EXIT_GAME = 2;
    /** Opens the port's cheat menu, as F10 on the desktop. */
    static final int UI_KEY_CHEATS = 3;
    static native void nativeGameMenuKey(int key);
    /** The game's text dialog: {prompt, current text} once when the keyboard should open, otherwise null. */
    static native String[] nativeTextInputRequest();
    static native void nativeTextInputFinish(String text, boolean accepted);
    /** Game audio plays only while the game screen is in the foreground; stale audio is dropped on return. */
    static native void nativeAudioForeground(boolean foreground);
    /** Mutes game audio while another app holds audio focus. */
    static native void nativeAudioFocus(boolean focus);
    /** The game screen's surface, or null after surfaceDestroyed; false when the renderer did not let go in time. */
    static native boolean nativeGameSurface(Surface surface);
    static native void nativeGameSurfaceVisible(boolean visible);
    /** The screen's safe area in pixels of a width x height view: the overlay's corner panels stay inside it. */
    static native void nativeGameSafeArea(int left, int top, int right, int bottom, int width, int height);
    /** Guest flips presented so far; 0 without the video core. */
    static native long nativeGameFrames();
    /** {done, total} bytes of the running controller icon preparation (total 0: not measured yet); null when none runs. */
    static native long[] nativeGamePreparation();
    /** The installed build's title ID, a newline and its label ("CUSA57767 1.00 USA"); "" when none. */
    static native String nativeActiveGame(String gameDir);

    /** Called on the installing thread. */
    interface InstallListener {
        void stage(int number, String text);
        void source(String text);
        void file(String path);
        void progress(long done, long total);
    }

    /**
     * Installs a package read through {@code fd} (when not negative) or the folder {@code source} into {@code gameDir}
     * with the desktop installer; {outcome ("installed", "already installed", "cancelled" or "failed"), report, source
     * summary}. {@code reinstall} installs in full even when the package's build is the active, ready one.
     */
    static native String[] nativeInstallGame(int fd, String name, String source, String gameDir, boolean prepared,
                                             boolean reinstall, InstallListener listener);
    /** From any thread: the running install or benchmark stops at its next block and removes its staging folders. */
    static native void nativeCancelInstall();
    /** Clears a finished installation's cancel request; only through InstallCancel.begin, before nativeInstallGame. */
    static native void nativeBeginInstall();
    static native String nativeInstalledGameInfo(String gameDir);
    /** Bounded storage benchmark in an isolated temp folder under {@code gameDir}. */
    static native String nativeStorageBenchmark(String gameDir);
    /** Bounded PKG extraction benchmark reading {@code fd} into an isolated temp folder under {@code gameDir}. */
    static native String nativePkgBenchmark(int fd, String name, String gameDir);
    /** Starts the smoke test's render thread; it renders once a surface is set and the activity is visible. */
    static native boolean nativeSmokeStart();
    /** The current surface, or null after surfaceDestroyed; false when the renderer did not let go in time. */
    static native boolean nativeSmokeWindow(Surface surface);
    static native void nativeSmokeVisible(boolean visible);
    /** "running" or "done" on the first line, then the current summary. Never blocks. */
    static native String nativeSmokeStatus();
    static native String nativeSmokeStop();

    // The desktop launcher (video core builds only): every page, drawn on LauncherActivity's surface.
    /** Blocks until Play (1), Quit (0) or a failure (-1); {@code baseDir} holds assets/launcher. */
    static native int nativeLauncherRun(String gameDir, String baseDir);
    /** The Bug Report's privacy filter over whole log lines; null when it failed. */
    static native byte[] nativeScrubLog(byte[] lines, String gameDir);
    /** The launcher's surface, or null after surfaceDestroyed; false when it did not let go in time. */
    static native boolean nativeLauncherSurface(Surface surface);
    /** action 0 down, 1 move, 2 up, 3 cancel; x and y from 0 to 1 across the surface. */
    static native void nativeLauncherTouch(int action, int finger, float x, float y);
    static native void nativeLauncherText(String text);
    static final int LAUNCHER_KEY_BACKSPACE = 0;
    static final int LAUNCHER_KEY_ENTER = 1;
    static final int LAUNCHER_KEY_DELETE = 2;
    static final int LAUNCHER_KEY_LEFT = 3;
    static final int LAUNCHER_KEY_RIGHT = 4;
    static final int LAUNCHER_KEY_TAB = 5;
    static final int LAUNCHER_PAD_UP = 6;
    static final int LAUNCHER_PAD_DOWN = 7;
    static final int LAUNCHER_PAD_LEFT = 8;
    static final int LAUNCHER_PAD_RIGHT = 9;
    static final int LAUNCHER_PAD_ACTIVATE = 10;
    static final int LAUNCHER_PAD_CANCEL = 11;
    static final int LAUNCHER_PAD_L1 = 12;
    static final int LAUNCHER_PAD_R1 = 13;
    static final int LAUNCHER_PAD_WEST = 14;
    static final int LAUNCHER_PAD_NORTH = 15;
    static final int LAUNCHER_PAD_START = 16;
    static final int LAUNCHER_PAD_L3 = 17;
    static final int LAUNCHER_PAD_R3 = 18;
    static native void nativeLauncherKey(int key);
    /** Closes the open popup, as Escape on the desktop. */
    static native void nativeLauncherBack();
    static native void nativeLauncherFocus(boolean focused);
    /** Ends a running launcher as its Quit button does. */
    static native void nativeLauncherQuit();
    /** True while a launcher text field has the focus. */
    static native boolean nativeLauncherWantsText();
    /** Ends the focused field's edit, keeping its text (never Escape, which reverts it). */
    static native void nativeLauncherHideKeyboard();
    /** The Android screen the launcher asked for, once (sos::AndroidAction in launcher/host.h); 0 when none. */
    static native int nativeLauncherAndroidAction();
    /** The address the launcher asked to open (trg::OpenUrl), once; null when none. */
    static native String nativeLauncherTakeLink();
    /** The text the launcher copied (ImGui::SetClipboardText), once; null when none. */
    static native String nativeLauncherTakeCopy();
    /** The system picker's answer for the launcher (sos::AndroidPick): a package descriptor it then owns. */
    static native void nativeLauncherPickPackage(int fd);
    /** A chosen folder's copy in the app, which the launcher installs from. */
    static native void nativeLauncherPickFolder(String path);
    static native void nativeLauncherPickProgress(long done, long total);
    /** Nothing to install: cancelled, or failed with {@code detail} (English; the launcher translates it). */
    static native void nativeLauncherPickEnded(boolean cancelled, String detail);
    /** True once after the launcher's Cancel while a chosen folder is copied. */
    static native boolean nativeLauncherPickCancelRequested();
    /** A command of the launcher's GPU Driver section (VulkanDriverStore.command, or "import"), once; null when none. */
    static native String nativeLauncherTakeDriverCommand();
    /** A driver command's answer: {@code message} in English (the launcher translates it) and the refreshed catalog. */
    static native void nativeLauncherDriverResult(boolean ok, String message, String catalog);
    /** A chosen folder, listed but not copied, waiting for the launcher's Install Game confirmation. */
    static native void nativeLauncherPickFolderScanned(byte[] sfo, long payload, long largest);
    /** The volumes the game can be installed on (StorageVolumes.format), at start and as storage comes and goes. */
    static native void nativeLauncherVolumes(String text);
    /** The launcher's next storage request, once: "volumes", "copy\t<root>" or "forget"; null when none. */
    static native String nativeLauncherTakeStorageRequest();
    /** True while the launcher installs or moves the game: the screen stays on. */
    static native boolean nativeLauncherBusy();
    /** The active game storage folder (prepared/ and image/ live in it); "" while its storage is absent. */
    static native String nativeGameStorageRoot(String gameDir);
    static final int LAUNCHER_ACTION_IMPORT_PKG = 1;
    static final int LAUNCHER_ACTION_IMPORT_FOLDER = 2;
    static final int LAUNCHER_ACTION_RECOVERY = 3;

    /** The surface pixels the system keyboard covers (0 when hidden) and the display density, for the launcher. */
    static native void nativeLauncherLayout(int keyboardCovers, float density, float fontScale);
}
