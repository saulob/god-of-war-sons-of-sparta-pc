// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.sonsofspartapc;

/**
 * When the game screen gives a boot up: no first frame while the player was watching, or a stop that never finishes,
 * whether the player, the system or the game itself started it.
 */
final class BootDeadline {
    static final long FIRST_FRAME_LIMIT_MS = 180_000;
    // A stop first lets a save in progress finish (up to 5 s natively), then drains the guest threads (up to 5 s).
    static final long STOP_LIMIT_MS = 15_000;
    private static final long NEVER = -1;

    private long startedAt;
    private long awaySince = NEVER;
    private long awayMs;
    private long stopSince = NEVER;

    void begin(long now) {
        startedAt = now;
        awaySince = NEVER;
        awayMs = 0;
        stopSince = NEVER;
    }

    /** No frame is presented while the game screen is away, so that time is not the game's. */
    void visible(boolean visible, long now) {
        if (!visible && awaySince == NEVER) {
            awaySince = now;
        } else if (visible && awaySince != NEVER) {
            awayMs += now - awaySince;
            awaySince = NEVER;
        }
    }

    boolean firstFrameOverdue(long now, long preparationMs, long frames) {
        if (stopSince != NEVER || frames != 0) return false;
        long away = awayMs + (awaySince == NEVER ? 0 : now - awaySince);
        return now - startedAt - preparationMs - away >= FIRST_FRAME_LIMIT_MS;
    }

    /** The first call starts the stop's clock. True for that call. */
    boolean stopping(long now) {
        if (stopSince != NEVER) return false;
        stopSince = now;
        return true;
    }

    boolean stopOverdue(long now) {
        return stopSince != NEVER && now - stopSince >= STOP_LIMIT_MS;
    }
}
