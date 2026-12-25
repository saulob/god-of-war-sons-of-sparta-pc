// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.sonsofspartapc;

import android.app.Activity;
import android.app.AlertDialog;
import android.app.Dialog;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.graphics.Color;
import android.hardware.input.InputManager;
import android.media.AudioAttributes;
import android.media.AudioFocusRequest;
import android.media.AudioManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.Process;
import android.os.SystemClock;
import android.provider.Settings;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.RoundedCorner;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.view.Gravity;
import android.view.inputmethod.EditorInfo;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Paths;
import java.util.ArrayList;
import java.util.List;

/**
 * Boot game with the video core (-Gpu builds), in the ":native" process: this activity owns the surface the renderer
 * draws on and the game boots on its own thread. The video core runs once per process, so the process ends with the
 * activity; a crash or a stuck guest thread never takes the launcher with it. Gamepad keys and sticks and the
 * on-screen controller go to the guest pad; a gamepad's B or Back never acts as Android Back, and Android Back closes
 * the in-game Options overlay when it is open, otherwise opens the game menu.
 */
public final class GameActivity extends Activity implements SurfaceHolder.Callback, InputManager.InputDeviceListener {
    static final String EXTRA_LOG = "log";
    static final String EXTRA_GAME = "game";
    /** SystemClock.uptimeMillis() at PLAY: CLOCK_MONOTONIC, which the native startup times use. */
    static final String EXTRA_PLAYED_AT = "played_at";
    static final String EXTRA_RESULT = "result";
    /** True when the player ended the game (Exit Game or the game menu's stop), not a failure or a watchdog. */
    static final String EXTRA_CLEAN = "clean";
    /** The game's process, which ends shortly after its screen: the next game needs a new one. */
    static final String EXTRA_PID = "pid";
    static final String EXTRA_EXIT_GAME = "exit_game";
    static final String EXTRA_EXIT_FROZEN = "exit_frozen";
    private static final long WATCH_MS = 1_000;
    private static final long EXIT_DELAY_MS = 500;
    private static final long SAVE_EXIT_LIMIT_MS = 6_000;
    private static final long SAVE_POLL_MS = 100;
    private static final long TEXT_POLL_MS = 200;
    private static final long PREPARATION_POLL_MS = 200;
    private static final long HEARTBEAT_MS = 60_000;
    private static final long STALL_MS = 15_000;

    private final Handler handler = new Handler(Looper.getMainLooper());
    private final Runnable watch = this::watch;
    private final Runnable textPoll = this::pollTextInput;
    private final PadRumble rumble = new PadRumble();
    private final Runnable rumblePoll = this::pollRumble;
    private final Runnable preparationPoll = this::pollPreparation;
    private final PreparationProgress preparation = new PreparationProgress();
    private View preparationPanel;
    private ProgressBar preparationBar;
    private AlertDialog textEntry;
    private String log = "";
    private String game = "";
    private String result;
    private boolean ready;
    private boolean booting;
    private String storageRoot = "";
    private boolean mediaRegistered;
    private long bootStartedAt;
    private final BootDeadline deadline = new BootDeadline();
    private boolean clean;
    private boolean foreground;
    private long lastFrames;
    private boolean driverConfirmed;
    private long lastFrameAt;
    private long lastHeartbeatAt;
    private long stallLoggedAt;
    private SurfaceView surface;
    private SafeArea safeArea = new SafeArea(0, 0, 0, 0);
    private TextView report;
    private ScrollView reportScroll;
    private TouchSettings touchSettings;
    private TouchControllerOverlay touch;
    private Dialog menu;
    private String gamepads;
    private boolean onScreenApplied;
    private boolean settingsButtonApplied;
    private final ImmersiveBars barState = new ImmersiveBars();
    private final Runnable recheckBars = this::recheckBars;
    private AudioManager audio;
    private AudioFocusRequest audioFocus;
    /** ComponentCallbacks2.TRIM_MEMORY_RUNNING_LOW, whose constant is deprecated. */
    private static final int TRIM_RUNNING_LOW = 10;

    private final TouchControllerOverlay.Host touchHost = new TouchControllerOverlay.Host() {
        @Override
        public void pad(TouchLayout.Pad pad) {
            NativeBridge.nativePadVirtual(pad.buttons, pad.touchpad, pad.lx, pad.ly, pad.rx, pad.ry, pad.l2, pad.r2);
        }

        @Override
        public void surface(int action, int finger, float x, float y, long timeMs) {
            NativeBridge.nativePadTouch(action, finger, x, y, timeMs * 1_000_000L);
        }

        @Override
        public void menu() {
            showMenu();
        }

        @Override
        public void layoutChanged() {
            saveTouchSettings();
        }
    };

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        String path = getIntent().getStringExtra(EXTRA_LOG);
        String dir = getIntent().getStringExtra(EXTRA_GAME);
        log = path == null ? "" : path;
        game = dir == null ? "" : dir;
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        WindowManager.LayoutParams window = getWindow().getAttributes();
        window.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
        getWindow().setAttributes(window);
        FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(Color.BLACK);
        surface = new SurfaceView(this);
        root.addView(surface, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT));
        report = new TextView(this);
        report.setTextColor(Color.WHITE);
        report.setTextSize(11);
        reportScroll = new ScrollView(this);
        reportScroll.setBackgroundColor(0xD0000000);
        reportScroll.addView(report);
        reportScroll.setVisibility(View.GONE);
        root.addView(preparationPanel(), new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT));
        root.addView(reportScroll, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT));
        setContentView(root);
        immersive(ImmersiveBars.Event.CREATE);
        String error = NativeWorkerService.ensureNative(this, log);
        if (error != null) {
            show(error);
            return;
        }
        ready = true;
        root.setOnApplyWindowInsetsListener((view, insets) -> {
            safeArea = safeAreaOf(insets);
            sendSafeArea(view.getWidth(), view.getHeight());
            watchBars(insets.isVisible(WindowInsets.Type.statusBars()) || insets.isVisible(WindowInsets.Type.navigationBars()));
            return insets;
        });
        touchSettings = TouchSettings.load(new File(new File(getFilesDir(), "touch"), "controls.properties"));
        touch = new TouchControllerOverlay(this, touchSettings, touchHost);
        touch.prompts(ControllerPrompts.of(getFilesDir()));
        root.addView(touch, root.indexOfChild(reportScroll), new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));
        surface.getHolder().addCallback(this);
        setVolumeControlStream(AudioManager.STREAM_MUSIC);
        audio = getSystemService(AudioManager.class);
        audioFocus = new AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
                .setAudioAttributes(new AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_GAME)
                        .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC).build())
                .setOnAudioFocusChangeListener(this::audioFocusChanged, handler)
                .build();
        InputManager input = getSystemService(InputManager.class);
        if (input != null) input.registerInputDeviceListener(this, handler);
        watchGameStorage();
        onScreenApplied = touchSettings.onScreenController;
        settingsButtonApplied = touchSettings.settingsButton;
        NativeWorkerService.mark(log, "game screen: on-screen controller " + onScreenState() + ", settings button "
                + settingsButtonState() + ", navigation " + navigationMode());
        if (touchSettings.upgradedFromAuto) {
            NativeWorkerService.mark(log, "game screen: the removed Auto touch control setting is now On");
            saveTouchSettings();
        }
        applyTouchSettings();
        updatePads();
    }

    /** The first-run controller icon preparation, over the black game surface while it runs. */
    private View preparationPanel() {
        AndroidText language = AndroidText.of(getFilesDir());
        float density = getResources().getDisplayMetrics().density;
        LinearLayout panel = new LinearLayout(this);
        panel.setOrientation(LinearLayout.VERTICAL);
        panel.setGravity(Gravity.CENTER);
        int pad = Math.round(32 * density);
        panel.setPadding(pad, pad, pad, pad);
        panel.setBackgroundColor(Color.BLACK);
        TextView title = new TextView(this);
        title.setTextColor(Color.WHITE);
        title.setTextSize(20);
        title.setText(language.t("Preparing controller button icons"));
        panel.addView(title);
        TextView note = new TextView(this);
        note.setTextColor(0xFFB0B0B0);
        note.setTextSize(14);
        note.setText(language.t("This is a one-time setup."));
        panel.addView(note);
        preparationBar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        preparationBar.setMax(PreparationProgress.SCALE);
        preparationBar.setIndeterminate(true);
        LinearLayout.LayoutParams bar = new LinearLayout.LayoutParams(Math.round(320 * density),
                LinearLayout.LayoutParams.WRAP_CONTENT);
        bar.topMargin = Math.round(16 * density);
        panel.addView(preparationBar, bar);
        panel.setVisibility(View.GONE);
        preparationPanel = panel;
        return panel;
    }

    private void pollPreparation() {
        if (!booting) {
            if (preparation.update(null, SystemClock.elapsedRealtime())) preparationPanel.setVisibility(View.GONE);
            return;
        }
        long now = SystemClock.elapsedRealtime();
        boolean wasActive = preparation.active();
        if (preparation.update(NativeBridge.nativeGamePreparation(), now)) {
            int share = preparation.share();
            preparationBar.setIndeterminate(share == PreparationProgress.UNKNOWN);
            if (share != PreparationProgress.UNKNOWN) preparationBar.setProgress(share);
            preparationPanel.setVisibility(preparation.active() ? View.VISIBLE : View.GONE);
            if (wasActive != preparation.active()) {
                NativeWorkerService.mark(log, preparation.active() ? "game screen: controller icon preparation shown"
                        : "game screen: controller icon preparation ended after " + preparation.elapsedMs(now) + " ms");
            }
        }
        handler.postDelayed(preparationPoll, PREPARATION_POLL_MS);
    }

    /** Game Storage on a card that is ejected or removed while the game runs: the game is stopped, saves are internal. */
    private void watchGameStorage() {
        try {
            storageRoot = NativeBridge.nativeGameStorageRoot(game);
        } catch (UnsatisfiedLinkError e) {
            storageRoot = "";
        }
        if (storageRoot.isEmpty() || storageRoot.startsWith(getFilesDir().getAbsolutePath())) return;
        IntentFilter filter = new IntentFilter();
        filter.addAction(Intent.ACTION_MEDIA_EJECT);
        filter.addAction(Intent.ACTION_MEDIA_UNMOUNTED);
        filter.addAction(Intent.ACTION_MEDIA_REMOVED);
        filter.addAction(Intent.ACTION_MEDIA_BAD_REMOVAL);
        filter.addDataScheme("file");
        if (Build.VERSION.SDK_INT >= 33) registerReceiver(mediaReceiver, filter, Context.RECEIVER_NOT_EXPORTED);
        else registerReceiver(mediaReceiver, filter);
        mediaRegistered = true;
    }

    private final BroadcastReceiver mediaReceiver = new BroadcastReceiver() {
        @Override
        public void onReceive(Context context, Intent intent) {
            Uri data = intent.getData();
            if (data == null || !StorageVolumes.within(storageRoot, data.getPath())) return;
            NativeWorkerService.mark(log, "game screen: the game storage is no longer available (" + intent.getAction() + ")");
            if (booting) requestStop("the game storage was removed");
        }
    };

    private String onScreenState() {
        return touchSettings.onScreenController ? "On (player 1)" : "Off";
    }

    private String settingsButtonState() {
        return touchSettings.settingsButton ? "On" : "Off";
    }

    /** Settings.Secure navigation_mode: 0 three buttons, 1 two buttons, 2 gestures. */
    private String navigationMode() {
        try {
            switch (Settings.Secure.getInt(getContentResolver(), "navigation_mode")) {
                case 0: return "three buttons";
                case 1: return "two buttons";
                case 2: return "gestures";
                default: return "unknown";
            }
        } catch (Settings.SettingNotFoundException | RuntimeException e) {
            return "unknown";
        }
    }

    static boolean isGamepad(InputDevice device) {
        if (device == null || device.isVirtual()) return false;
        int sources = device.getSources();
        return (sources & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
                || (sources & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK;
    }

    /** The same gamepad across reconnects, as the desktop's SDL GUID and path hash. */
    static long padIdentity(String descriptor) {
        if (descriptor == null || descriptor.isEmpty()) return 0;
        long hash = 0xcbf29ce484222325L;
        for (byte b : descriptor.getBytes(StandardCharsets.UTF_8)) hash = (hash ^ (b & 0xff)) * 0x100000001b3L;
        return hash != 0 ? hash : 1;
    }

    private void updatePads() {
        List<InputDevice> pads = new ArrayList<>();
        for (int id : InputDevice.getDeviceIds()) {
            InputDevice device = InputDevice.getDevice(id);
            if (isGamepad(device)) pads.add(device);
        }
        int[] ids = new int[pads.size()], numbers = new int[pads.size()];
        long[] identities = new long[pads.size()];
        for (int i = 0; i < pads.size(); ++i) {
            ids[i] = pads.get(i).getId();
            identities[i] = padIdentity(pads.get(i).getDescriptor());
            numbers[i] = pads.get(i).getControllerNumber();
        }
        NativeBridge.nativePadDevices(ids, identities, numbers);
        logGamepads(pads);
    }

    /** Vendor, product and sources only: a device name can hold its owner's name. */
    private void logGamepads(List<InputDevice> pads) {
        StringBuilder found = new StringBuilder();
        for (InputDevice pad : pads) {
            found.append(String.format(java.util.Locale.ROOT, " [%04x:%04x sources 0x%08x]", pad.getVendorId(),
                    pad.getProductId(), pad.getSources()));
        }
        String now = pads.size() + found.toString();
        if (now.equals(gamepads)) return;
        gamepads = now;
        NativeWorkerService.mark(log, "game screen: gamepads " + now);
    }

    private void applyTouchSettings() {
        boolean shown = touchSettings.onScreenController;
        if (shown != onScreenApplied) {
            onScreenApplied = shown;
            NativeWorkerService.mark(log, "game screen: on-screen controller turned " + onScreenState());
        }
        if (touchSettings.settingsButton != settingsButtonApplied) {
            settingsButtonApplied = touchSettings.settingsButton;
            NativeWorkerService.mark(log, "game screen: settings button turned " + settingsButtonState());
        }
        NativeBridge.nativePadVirtualEnabled(shown);
        touch.apply(shown, touchSettings.settingsButton);
    }

    private void saveTouchSettings() {
        try {
            touchSettings.save();
        } catch (IOException e) {
            NativeWorkerService.mark(log, "game screen: touch settings not saved: " + e.getMessage());
        }
    }

    private void releaseInput() {
        if (!ready) return;
        touch.release();
        NativeBridge.nativePadRelease();
        rumble.stop();
    }

    private void showMenu() {
        if (!ready || result != null || (menu != null && menu.isShowing())) return;
        releaseInput();
        AndroidText text = AndroidText.of(getFilesDir());
        touch.language(text);
        touch.prompts(ControllerPrompts.of(getFilesDir()));
        menu = TouchMenu.show(this, touchSettings, text, new TouchMenu.Host() {
            @Override
            public void options() {
                NativeBridge.nativeGameMenuKey(NativeBridge.UI_KEY_OPTIONS);
            }

            @Override
            public void changed() {
                applyTouchSettings();
                saveTouchSettings();
            }

            @Override
            public void editLayout() {
                touch.edit(null);
            }

            @Override
            public void resetLayout() {
                touch.resetLayout();
            }

            @Override
            public void cheats() {
                NativeBridge.nativeGameMenuKey(NativeBridge.UI_KEY_CHEATS);
            }

            @Override
            public void touchpadRight() {
                touch.tapTouchpadRight();
            }

            @Override
            public void exitGame() {
                NativeBridge.nativeGameMenuKey(NativeBridge.UI_KEY_EXIT_GAME);
            }
        });
    }

    // From API 35 the system enforces edge-to-edge for this target, so only API 30 to 34 need the call.
    @SuppressWarnings("deprecation")
    private void drawBehindSystemBars() {
        if (Build.VERSION.SDK_INT < 35) getWindow().setDecorFitsSystemWindows(false);
    }

    private void immersive(ImmersiveBars.Event event) {
        if (!barState.hide(event)) return;
        drawBehindSystemBars();
        hideBars(getWindow());
    }

    /** A swipe from the edge still shows the bars for a moment; they never stay. */
    static void hideBars(Window window) {
        WindowInsetsController bars = window.getInsetsController();
        if (bars == null) return;
        bars.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
        bars.hide(WindowInsets.Type.systemBars());
    }

    /** A dialog is a window of its own, with bars of its own. */
    static void showImmersive(Dialog dialog) {
        dialog.show();
        hideBars(dialog.getWindow());
    }

    private void watchBars(boolean visible) {
        long wait = barState.insets(visible);
        if (wait > 0) handler.postDelayed(recheckBars, wait);
    }

    private void recheckBars() {
        WindowInsets now = getWindow().getDecorView().getRootWindowInsets();
        boolean visible = now != null && (now.isVisible(WindowInsets.Type.statusBars())
                || now.isVisible(WindowInsets.Type.navigationBars()));
        if (!barState.recheck(visible)) return;
        if (barState.stayedVisible() <= 3) {
            NativeWorkerService.mark(log, "game screen: the system bars stayed visible; hidden again ("
                    + barState.stayedVisible() + ")");
        }
        immersive(ImmersiveBars.Event.RESUME);
    }

    @Override
    public void onWindowFocusChanged(boolean focus) {
        super.onWindowFocusChanged(focus);
        if (ready) NativeBridge.nativeGameInputFocus(focus && foreground);
        immersive(focus ? ImmersiveBars.Event.FOCUS_GAINED : ImmersiveBars.Event.FOCUS_LOST);
        if (!focus) releaseInput();
    }

    @Override
    public void onConfigurationChanged(android.content.res.Configuration config) {
        super.onConfigurationChanged(config);
        immersive(ImmersiveBars.Event.ORIENTATION);
    }

    @Override
    public void onInputDeviceAdded(int deviceId) {
        immersive(ImmersiveBars.Event.CONTROLLER);
        if (ready) updatePads();
    }

    @Override
    public void onInputDeviceRemoved(int deviceId) {
        immersive(ImmersiveBars.Event.CONTROLLER);
        if (ready) updatePads();
    }

    @Override
    public void onInputDeviceChanged(int deviceId) {
        if (ready) updatePads();
    }

    @Override
    public boolean dispatchKeyEvent(KeyEvent event) {
        int code = event.getKeyCode();
        if (!ready || !(KeyEvent.isGamepadButton(code) || isGamepad(event.getDevice()))) return super.dispatchKeyEvent(event);
        int action = event.getAction();
        if (action == KeyEvent.ACTION_UP || (action == KeyEvent.ACTION_DOWN && event.getRepeatCount() == 0)) {
            NativeBridge.nativePadKey(event.getDeviceId(), code, action == KeyEvent.ACTION_DOWN);
        }
        return true;
    }

    @Override
    public boolean dispatchGenericMotionEvent(MotionEvent event) {
        if (!ready || (event.getSource() & InputDevice.SOURCE_JOYSTICK) != InputDevice.SOURCE_JOYSTICK
                || event.getAction() != MotionEvent.ACTION_MOVE) {
            return super.dispatchGenericMotionEvent(event);
        }
        InputDevice device = event.getDevice();
        boolean zStick = device == null || device.getMotionRange(MotionEvent.AXIS_Z, event.getSource()) != null;
        NativeBridge.nativePadAxes(event.getDeviceId(), event.getAxisValue(MotionEvent.AXIS_X),
                event.getAxisValue(MotionEvent.AXIS_Y),
                event.getAxisValue(zStick ? MotionEvent.AXIS_Z : MotionEvent.AXIS_RX),
                event.getAxisValue(zStick ? MotionEvent.AXIS_RZ : MotionEvent.AXIS_RY),
                Math.max(event.getAxisValue(MotionEvent.AXIS_LTRIGGER), event.getAxisValue(MotionEvent.AXIS_BRAKE)),
                Math.max(event.getAxisValue(MotionEvent.AXIS_RTRIGGER), event.getAxisValue(MotionEvent.AXIS_GAS)),
                event.getAxisValue(MotionEvent.AXIS_HAT_X), event.getAxisValue(MotionEvent.AXIS_HAT_Y));
        return true;
    }

    private void boot() {
        if (booting || result != null) return;
        String mismatch = buildMismatch();
        if (mismatch != null) {
            NativeWorkerService.mark(log, "game screen: " + mismatch);
            show("STOP: " + mismatch + "\nInstall the APK built together with this native library.");
            return;
        }
        booting = true;
        bootStartedAt = SystemClock.elapsedRealtime();
        deadline.begin(bootStartedAt);
        deadline.visible(foreground, bootStartedAt);
        lastFrameAt = bootStartedAt;
        lastHeartbeatAt = bootStartedAt;
        NativeWorkerService.mark(log, "BEGIN " + NativeOperation.OP_GAME_BOOT + " (game screen)");
        long playedAt = getIntent().getLongExtra(EXTRA_PLAYED_AT, 0);
        if (playedAt > 0) {
            try {
                Os.setenv("SOS_STARTUP_PLAY", Long.toString(playedAt), true);
            } catch (ErrnoException e) {
                NativeWorkerService.mark(log, "game screen: startup times count from the process start (" + e.getMessage() + ")");
            }
        }
        new Thread(null, () -> {
            String text = NativeBridge.nativeGameBoot(game);
            NativeWorkerService.mark(log, "END " + NativeOperation.OP_GAME_BOOT);
            boolean exitGame = NativeBridge.nativeGameExitRequested();
            // An Exit Game the shutdown then failed is no clean end: its session log stays for the bug report.
            boolean bootClean = NativeBridge.nativeGameBootClean();
            runOnUiThread(() -> {
                booting = false;
                if (exitGame) {
                    clean = bootClean;
                    result = text;
                    leave();
                } else {
                    show(text);
                }
            });
        }, "sos-game-boot", 8 << 20).start();
        handler.postDelayed(watch, WATCH_MS);
        handler.postDelayed(textPoll, TEXT_POLL_MS);
        handler.postDelayed(rumblePoll, PadRumble.POLL_MS);
        handler.post(preparationPoll);
    }

    /** The game's vibration on the gamepads while it runs (Controller Rumble). */
    private void pollRumble() {
        if (!booting) {
            rumble.stop();
            return;
        }
        long now = SystemClock.elapsedRealtime();
        for (int player = 1; player <= PadRumble.PLAYERS; ++player)
            rumble.update(player, NativeBridge.nativePadRumble(player), NativeBridge.nativePadDevice(player), now);
        handler.postDelayed(rumblePoll, PadRumble.POLL_MS);
    }

    /** The game's text dialog (a character's name, a message) takes the Android keyboard. */
    private void pollTextInput() {
        if (!booting) return;
        String[] request = NativeBridge.nativeTextInputRequest();
        if (request != null) showTextEntry(request[0], request[1]);
        handler.postDelayed(textPoll, TEXT_POLL_MS);
    }

    private void showTextEntry(String prompt, String text) {
        releaseInput();
        EditText field = new EditText(this);
        field.setSingleLine(true);
        field.setText(text);
        field.setSelectAllOnFocus(true);
        field.setImeOptions(EditorInfo.IME_ACTION_DONE);
        boolean[] answered = {false};
        java.util.function.BiConsumer<String, Boolean> finish = (value, accepted) -> {
            if (answered[0]) return;
            answered[0] = true;
            NativeBridge.nativeTextInputFinish(value, accepted);
        };
        AndroidText language = AndroidText.of(getFilesDir());
        textEntry = new AlertDialog.Builder(this).setTitle(prompt.isEmpty() ? language.t("Enter text") : prompt)
                .setView(field)
                .setPositiveButton(language.t("OK"), (d, which) -> finish.accept(field.getText().toString(), true))
                .setNegativeButton(language.t("Cancel"), (d, which) -> finish.accept(null, false))
                .setOnDismissListener(d -> finish.accept(null, false))
                .create();
        field.setOnEditorActionListener((view, action, event) -> {
            if (action != EditorInfo.IME_ACTION_DONE) return false;
            finish.accept(field.getText().toString(), true);
            textEntry.dismiss();
            return true;
        });
        textEntry.getWindow().setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_STATE_ALWAYS_VISIBLE);
        showImmersive(textEntry);
        field.requestFocus();
    }

    /** Bounded: a boot that never presents, or that does not stop when asked, ends with its process. */
    private void watch() {
        if (!booting) return;
        long now = SystemClock.elapsedRealtime();
        // The one-time icon preparation is measured work with its own progress, not a boot that hangs.
        if (deadline.firstFrameOverdue(now, preparation.elapsedMs(now), NativeBridge.nativeGameFrames())) {
            requestStop("no frame was presented within " + BootDeadline.FIRST_FRAME_LIMIT_MS / 1000 + " s");
        }
        // Exit Game and the runtime's own stops start natively, without requestStop.
        if (NativeBridge.nativeGameStopping() && deadline.stopping(now)) {
            NativeWorkerService.mark(log, "game screen: the game is stopping");
        }
        if (deadline.stopOverdue(now)) {
            NativeWorkerService.mark(log, "END " + NativeOperation.OP_GAME_BOOT + ": still running "
                    + BootDeadline.STOP_LIMIT_MS / 1000 + " s after the stop began; ending the worker process");
            result = "The boot did not stop in time; the worker process was ended. See the diagnostic log.";
            leave();
            return;
        }
        heartbeat(now);
        handler.postDelayed(watch, WATCH_MS);
    }

    /**
     * Only writes to the session log, so a freeze without a crash still leaves a trace for the Bug Report; it never
     * stops the game.
     */
    private void heartbeat(long now) {
        long frames = NativeBridge.nativeGameFrames();
        if (frames != lastFrames) {
            if (stallLoggedAt != 0) {
                NativeWorkerService.mark(log, "game screen: frames resumed after " + (now - lastFrameAt) / 1000
                        + " s without a new frame");
                stallLoggedAt = 0;
            }
            lastFrames = frames;
            lastFrameAt = now;
            if (frames > 0) confirmDriver();
        } else if (foreground && frames > 0 && stallLoggedAt == 0 && now - lastFrameAt >= STALL_MS) {
            stallLoggedAt = now;
            NativeWorkerService.mark(log, "game screen: no new frame for " + (now - lastFrameAt) / 1000
                    + " s in the foreground (" + frames + " frames so far, rss " + residentMiB() + " MiB)");
        }
        if (now - lastHeartbeatAt >= HEARTBEAT_MS) {
            lastHeartbeatAt = now;
            NativeWorkerService.mark(log, "heartbeat: " + (now - bootStartedAt) / 1000 + " s, " + frames
                    + " frames, rss " + residentMiB() + " MiB, " + (foreground ? "foreground" : "background"));
        }
    }

    /** The first frame proves the driver of this start works (DriverHealth). */
    private void confirmDriver() {
        if (driverConfirmed) return;
        driverConfirmed = true;
        File runtime = new File(new File(game, "user"), GpuRecord.FILE);
        java.util.Map<String, String> record = GpuRecord.read(runtime, 1);
        try {
            if (DriverHealth.succeeded(VulkanDriverStore.root(this), Process.myPid(), record.getOrDefault("api", ""),
                    record.getOrDefault("device", ""))) {
                NativeWorkerService.mark(log, "Vulkan driver: " + record.getOrDefault("driver_name", "package")
                        + " presented the first frame");
            }
        } catch (IOException | RuntimeException e) {
            NativeWorkerService.mark(log, "Vulkan driver: start record not closed (" + e.getMessage() + ")");
        }
    }

    private static long residentMiB() {
        try {
            String[] fields = new String(Files.readAllBytes(Paths.get("/proc/self/statm")), StandardCharsets.US_ASCII)
                    .trim().split(" ");
            return Long.parseLong(fields[1]) * Os.sysconf(OsConstants._SC_PAGESIZE) >> 20;
        } catch (IOException | RuntimeException e) {
            return -1;
        }
    }

    /** Null when the Java code and the native library come from the same build. */
    private static String buildMismatch() {
        String java = BuildConfig.SOS_BUILD_FINGERPRINT;
        String nativeBuild;
        try {
            nativeBuild = NativeBridge.nativeBuildFingerprint();
        } catch (UnsatisfiedLinkError e) {
            nativeBuild = "none";
        }
        if (java.equals(nativeBuild)) return null;
        return "build MISMATCH: Java code " + java + ", native library " + nativeBuild;
    }

    private void requestStop(String why) {
        if (!deadline.stopping(SystemClock.elapsedRealtime())) return;
        NativeWorkerService.mark(log, "game screen: stop requested: " + why);
        NativeBridge.nativeCancelGameBoot();
    }

    private void show(String text) {
        result = text;
        handler.removeCallbacks(watch);
        handler.removeCallbacks(textPoll);
        handler.removeCallbacks(rumblePoll);
        handler.removeCallbacks(preparationPoll);
        if (preparationPanel != null) preparationPanel.setVisibility(View.GONE);
        rumble.stop();
        if (menu != null) menu.dismiss();
        if (textEntry != null) textEntry.dismiss();
        if (touch != null) {
            releaseInput();
            touch.setVisibility(View.GONE);
        }
        report.setText(text + "\n\n" + AndroidText.of(getFilesDir()).t("Back returns to the launcher."));
        reportScroll.setVisibility(View.VISIBLE);
    }

    @Override
    public void surfaceCreated(SurfaceHolder holder) {
        publish(holder);
    }

    @Override
    public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        publish(holder);
        sendSafeArea(width, height);
        immersive(ImmersiveBars.Event.SURFACE);
        boot();
    }

    private static SafeArea safeAreaOf(WindowInsets insets) {
        android.graphics.Insets cutout = insets.getInsets(WindowInsets.Type.displayCutout());
        int[] radii = new int[4];
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            int[] corners = {RoundedCorner.POSITION_TOP_LEFT, RoundedCorner.POSITION_TOP_RIGHT,
                    RoundedCorner.POSITION_BOTTOM_RIGHT, RoundedCorner.POSITION_BOTTOM_LEFT};
            for (int i = 0; i < corners.length; i++) {
                RoundedCorner corner = insets.getRoundedCorner(corners[i]);
                radii[i] = corner == null ? 0 : corner.getRadius();
            }
        }
        return SafeArea.of(cutout.left, cutout.top, cutout.right, cutout.bottom, radii);
    }

    /** The surface fills the view, so the overlay keeps its corner panels inside the same safe area. */
    private void sendSafeArea(int width, int height) {
        if (!ready || width <= 0 || height <= 0) return;
        SafeArea area = safeArea;
        NativeBridge.nativeGameSafeArea(area.left, area.top, area.right, area.bottom, width, height);
    }

    private void publish(SurfaceHolder holder) {
        if (!NativeBridge.nativeGameSurface(holder.getSurface()))
            NativeWorkerService.mark(log, "game screen: the renderer did not release the previous surface within 1.5 s");
    }

    @Override
    public void surfaceDestroyed(SurfaceHolder holder) {
        if (!NativeBridge.nativeGameSurface(null))
            NativeWorkerService.mark(log, "game screen: the renderer did not release the destroyed surface within 1.5 s");
    }

    /** Ducking is left to the system; a loss mutes the game until focus returns. */
    private void audioFocusChanged(int change) {
        NativeBridge.nativeAudioFocus(change == AudioManager.AUDIOFOCUS_GAIN
                || change == AudioManager.AUDIOFOCUS_LOSS_TRANSIENT_CAN_DUCK);
    }

    @Override
    protected void onResume() {
        super.onResume();
        foreground = true;
        deadline.visible(true, SystemClock.elapsedRealtime());
        immersive(ImmersiveBars.Event.RESUME);
        if (!ready) return;
        touch.language(AndroidText.of(getFilesDir()));
        touch.prompts(ControllerPrompts.of(getFilesDir()));
        NativeBridge.nativeGameInputFocus(hasWindowFocus());
        NativeBridge.nativeGameSurfaceVisible(true);
        boolean focus = audio == null
                || audio.requestAudioFocus(audioFocus) == AudioManager.AUDIOFOCUS_REQUEST_GRANTED;
        if (!focus) NativeWorkerService.mark(log, "game screen: audio focus was not granted; game audio is muted");
        NativeBridge.nativeAudioFocus(focus);
        NativeBridge.nativeAudioForeground(true);
        if (booting) {
            NativeWorkerService.mark(log, "game screen: in the foreground again, on-screen controller " + onScreenState());
        }
    }

    @Override
    public void onTrimMemory(int level) {
        super.onTrimMemory(level);
        if (ready && level >= TRIM_RUNNING_LOW) {
            NativeWorkerService.mark(log, "memory: the system asks to trim (level " + level + ")");
        }
    }

    @Override
    protected void onStart() {
        super.onStart();
        if (ready) NativeBridge.nativeGameBackground(false);
    }

    @Override
    protected void onStop() {
        if (ready) NativeBridge.nativeGameBackground(true);
        super.onStop();
    }

    @Override
    protected void onPause() {
        foreground = false;
        deadline.visible(false, SystemClock.elapsedRealtime());
        releaseInput();
        if (ready) {
            NativeBridge.nativeGameInputFocus(false);
            NativeBridge.nativeGameSurfaceVisible(false);
            NativeBridge.nativeAudioForeground(false);
            if (audio != null) audio.abandonAudioFocusRequest(audioFocus);
        }
        super.onPause();
    }

    @Override
    @SuppressWarnings("deprecation")
    public void onBackPressed() {
        if (booting) {
            if (touch != null && touch.editing()) touch.finishEdit();
            else if (NativeBridge.nativeGameMenuOpen()) NativeBridge.nativeGameMenuKey(NativeBridge.UI_KEY_BACK);
            else showMenu();
            return;
        }
        leave();
    }

    private void leave() {
        setResult(RESULT_OK, new Intent().putExtra(EXTRA_RESULT, result == null ? "no result" : result)
                .putExtra(EXTRA_CLEAN, clean).putExtra(EXTRA_PID, Process.myPid())
                .putExtra(EXTRA_EXIT_GAME, ready && NativeBridge.nativeGameExitRequested())
                .putExtra(EXTRA_EXIT_FROZEN, ready && NativeBridge.nativeGameExitFrozen()));
        finish();
    }

    @Override
    protected void onDestroy() {
        handler.removeCallbacks(watch);
        handler.removeCallbacks(textPoll);
        handler.removeCallbacks(rumblePoll);
        handler.removeCallbacks(preparationPoll);
        handler.removeCallbacks(recheckBars);
        rumble.stop();
        if (menu != null) menu.dismiss();
        if (textEntry != null) textEntry.dismiss();
        releaseInput();
        InputManager input = getSystemService(InputManager.class);
        if (input != null && ready) input.unregisterInputDeviceListener(this);
        if (mediaRegistered) unregisterReceiver(mediaReceiver);
        mediaRegistered = false;
        if (booting) requestStop("the game screen was destroyed");
        super.onDestroy();
        // Delayed so the system already holds the result of finish().
        if (ready) handler.postDelayed(() -> exitAfterSave(SystemClock.elapsedRealtime()), EXIT_DELAY_MS);
    }

    /** Ends the process once no save is being written, or after a bounded wait; the previous save survives either way. */
    private void exitAfterSave(long since) {
        long waited = SystemClock.elapsedRealtime() - since;
        if (NativeBridge.nativeGameSaveBusy() && waited < SAVE_EXIT_LIMIT_MS) {
            handler.postDelayed(() -> exitAfterSave(since), SAVE_POLL_MS);
            return;
        }
        if (waited > 0) NativeWorkerService.mark(log, "game screen: exit waited " + waited + " ms for a save");
        Process.killProcess(Process.myPid());
    }
}
