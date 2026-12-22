// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.sonsofspartapc;

/** The game screen's controller icon preparation display: shown only while native work runs, never invented progress. */
final class PreparationProgressTests {
    private PreparationProgressTests() {}

    private static void check(boolean ok, String what) {
        AndroidDiagnosticsTests.check(ok, "preparation progress: " + what);
    }

    static void run() {
        PreparationProgress p = new PreparationProgress();
        check(!p.active() && p.share() == PreparationProgress.UNKNOWN && p.elapsedMs(5_000) == 0, "nothing is shown before a preparation");
        check(!p.update(null, 1_000), "no preparation, no change");
        check(p.update(new long[] {0, 0}, 1_000) && p.active() && p.share() == PreparationProgress.UNKNOWN,
                "a preparation whose work is not measured yet is shown as indeterminate");
        check(p.update(new long[] {250, 1_000}, 1_200) && p.share() == 250, "measured work is shown as its share");
        check(!p.update(new long[] {250, 1_000}, 1_400), "the same share is no change");
        check(p.update(new long[] {5_000, 1_000}, 1_600) && p.share() == PreparationProgress.SCALE, "a share never passes the whole");
        check(p.update(new long[] {-3, 1_000}, 1_700) && p.share() == 0, "a share is never negative");
        check(p.elapsedMs(2_000) == 1_000, "the running time counts from when it was first seen");
        check(p.update(null, 3_000) && !p.active() && p.share() == PreparationProgress.UNKNOWN, "the display ends with the preparation");
        check(p.elapsedMs(10_000) == 2_000, "the finished time stays, so the first-frame limit leaves it out");
        check(!p.update(new long[] {1}, 11_000) && !p.active(), "a malformed answer is no preparation");
        check(p.update(new long[] {0, 10}, 12_000) && p.elapsedMs(12_500) == 2_500, "a second preparation adds to the time");
    }
}
