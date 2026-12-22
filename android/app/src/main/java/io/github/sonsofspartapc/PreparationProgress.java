// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.sonsofspartapc;

/**
 * The game screen's view of the first-run controller icon preparation (NativeBridge.nativeGamePreparation): whether it runs,
 * its measured share done, and how long it ran, which the first-frame limit does not count.
 */
final class PreparationProgress {
    static final int UNKNOWN = -1;
    static final int SCALE = 1000;

    private boolean active;
    private long startedAt;
    private long finishedMs;
    private int share = UNKNOWN;

    /** values: {done, total} bytes, or null when no preparation runs. True when what is shown changes. */
    boolean update(long[] values, long now) {
        boolean running = values != null && values.length == 2;
        int next = UNKNOWN;
        if (running && values[1] > 0) next = (int) (Math.min(Math.max(values[0], 0), values[1]) * SCALE / values[1]);
        boolean changed = running != active || next != share;
        if (running && !active) startedAt = now;
        if (!running && active) finishedMs += now - startedAt;
        active = running;
        share = running ? next : UNKNOWN;
        return changed;
    }

    boolean active() {
        return active;
    }

    /** 0..SCALE, or UNKNOWN while the amount of work is not measured yet. */
    int share() {
        return share;
    }

    long elapsedMs(long now) {
        return finishedMs + (active ? now - startedAt : 0);
    }
}
