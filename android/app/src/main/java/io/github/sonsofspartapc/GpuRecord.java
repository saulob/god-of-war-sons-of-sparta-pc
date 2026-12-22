// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.sonsofspartapc;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.LinkedHashMap;
import java.util.Map;

/** The Vulkan device the video core of a run opened (user/gpu_runtime.txt, launcher/android_gpu_record.h's keys). */
final class GpuRecord {
    static final String FILE = "gpu_runtime.txt";

    private GpuRecord() {}

    /** The record's keys, or an empty map when it is older than the run: the previous run's driver is not this one's. */
    static Map<String, String> read(File record, long runStartedMs) {
        Map<String, String> out = new LinkedHashMap<>();
        try {
            if (!record.isFile() || record.length() > 4096 || runStartedMs <= 0 || record.lastModified() < runStartedMs)
                return out;
            for (String line : new String(Files.readAllBytes(record.toPath()), StandardCharsets.UTF_8).split("\n")) {
                int eq = line.indexOf('=');
                if (eq > 0) out.put(line.substring(0, eq).trim(), line.substring(eq + 1).trim());
            }
        } catch (IOException | RuntimeException e) {
            out.clear();
        }
        return out;
    }
}
