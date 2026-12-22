// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.sonsofspartapc;

/** The game screen's limits on a boot without a picture and on a stop that never finishes. */
final class BootDeadlineTests {
    private BootDeadlineTests() {}

    private static void check(boolean ok, String what) {
        AndroidDiagnosticsTests.check(ok, "boot deadline: " + what);
    }

    static void run() {
        final long first = BootDeadline.FIRST_FRAME_LIMIT_MS, stop = BootDeadline.STOP_LIMIT_MS;
        BootDeadline d = new BootDeadline();
        d.begin(1_000);
        check(!d.firstFrameOverdue(1_000 + first - 1, 0, 0) && d.firstFrameOverdue(1_000 + first, 0, 0),
                "a boot without a frame ends at the limit");
        check(!d.firstFrameOverdue(1_000 + first, 0, 1), "a presented frame ends the first-frame limit");
        check(!d.firstFrameOverdue(1_000 + first, 500, 0), "the icon preparation is not counted");
        check(!d.stopOverdue(1_000 + 10 * stop), "a boot nobody stops has no stop limit");

        d.begin(0);
        d.visible(false, 10_000);
        d.visible(false, 20_000);
        check(!d.firstFrameOverdue(first + 60_000, 0, 0), "a screen that is away does not use up the limit");
        d.visible(true, 10_000 + 2 * first);
        d.visible(true, 20_000 + 2 * first);
        check(!d.firstFrameOverdue(3 * first - 1, 0, 0) && d.firstFrameOverdue(3 * first, 0, 0),
                "the limit goes on where it was when the screen returns");

        d.begin(0);
        check(d.stopping(5_000) && !d.stopping(9_000), "only the first stop starts the clock");
        check(!d.stopOverdue(5_000 + stop - 1) && d.stopOverdue(5_000 + stop), "a stop that never finishes ends at its limit");
        check(!d.firstFrameOverdue(first, 0, 0), "a stopping boot is judged by its stop only");
        d.begin(0);
        check(!d.stopOverdue(10 * stop), "a new boot starts without the last stop");
    }
}
