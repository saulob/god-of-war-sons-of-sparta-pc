// SPDX-License-Identifier: GPL-2.0-or-later
package io.github.sonsofspartapc;

import java.nio.charset.StandardCharsets;
import java.util.Map;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Share Device Diagnostics: one plain-text report the player hands over through the system share sheet. The app sends
 * nothing itself and knows no endpoint. Built from Dragon's Crown Pro PC's DeviceReport without its queue, report id or
 * upload. Paths, e-mail, network and hardware addresses are masked, and every line and the whole report are bounded.
 * Plain Java.
 */
final class DeviceReport {
    static final int MAX_BYTES = 16 * 1024;
    static final int MAX_LINE = 240;
    static final String TRUNCATED = "[report truncated]";
    /** gpu_runtime.txt keys worth sharing (launcher/android_gpu_record.h); driver_key and library hashes stay out. */
    static final String[] GPU_KEYS = {"device", "driver", "driver_family", "driver_source", "version", "api", "turnip",
            "profile", "requested", "missing", "fallbacks"};

    private static final Pattern PATH = Pattern.compile("(?<![\\w.])/(?:data|storage|sdcard|mnt|system|vendor|apex|proc|sys)(?:/[^\\s,;:'\"()]*)?");
    private static final Pattern EMAIL = Pattern.compile("[\\w.+-]+@[\\w-]+(?:\\.[\\w-]+)+");
    private static final Pattern IPV4 = Pattern.compile("\\b(?:\\d{1,3}\\.){3}\\d{1,3}\\b");
    private static final Pattern IPV6 = Pattern.compile("\\b(?:[0-9a-fA-F]{1,4}:){3,7}[0-9a-fA-F]{1,4}\\b");
    private static final Pattern MAC = Pattern.compile("\\b(?:[0-9a-fA-F]{2}[:-]){5}[0-9a-fA-F]{2}\\b");
    private static final Pattern LOG_LINE = Pattern.compile("^\\S+ \\[([^\\]]+)\\] ?(.*)$");

    private DeviceReport() {}

    /** Masks what could point at a person or a network; keeps hardware, driver and version facts. */
    static String scrub(String text) {
        if (text == null) return "";
        String out = PATH.matcher(text).replaceAll("<path>");
        out = EMAIL.matcher(out).replaceAll("<e-mail>");
        out = MAC.matcher(out).replaceAll("<hardware address>");
        out = IPV6.matcher(out).replaceAll("<address>");
        out = IPV4.matcher(out).replaceAll("<address>");
        StringBuilder bounded = new StringBuilder(out.length());
        for (String line : out.split("\r?\n", -1)) {
            StringBuilder clean = new StringBuilder(Math.min(line.length(), MAX_LINE));
            for (int i = 0; i < line.length() && clean.length() < MAX_LINE; i++) {
                char c = line.charAt(i);
                clean.append(c == '\t' || (c >= 0x20 && c != 0x7f) ? c : '?');
            }
            if (line.length() > MAX_LINE) clean.append(" [line shortened]");
            bounded.append(clean).append('\n');
        }
        return bounded.toString().replaceAll("\n+$", "\n");
    }

    /** The video core's record of the last run that opened a Vulkan device, in a fixed order. */
    static String gpuSection(Map<String, String> record) {
        if (record == null || record.isEmpty()) return "no game run has recorded its Vulkan device yet\n";
        StringBuilder out = new StringBuilder();
        for (String key : GPU_KEYS) {
            String value = record.get(key);
            if (value != null && !value.trim().isEmpty()) out.append(key).append(": ").append(value.trim()).append('\n');
        }
        return out.length() > 0 ? out.toString() : "the record holds no known field\n";
    }

    /**
     * The outcome lines of the last game session log (DiagnosticLog's "HH:mm:ss.SSS [source] line"): the session and
     * outcome records and any STOP or video core failure, never the whole log.
     */
    static String sessionSection(String tail) {
        if (tail == null || tail.isEmpty()) return "no game session log yet\n";
        StringBuilder out = new StringBuilder();
        for (String line : tail.split("\r?\n")) {
            Matcher m = LOG_LINE.matcher(line.trim());
            if (!m.matches()) continue;
            String source = m.group(1);
            String body = m.group(2);
            if (source.equals(DiagnosticLog.SESSION) || source.equals(SessionOutcome.SOURCE) || body.contains("STOP:")
                    || body.startsWith("GPU: video core not started"))
                out.append(line.trim()).append('\n');
        }
        return out.length() > 0 ? out.toString() : "the last game session recorded no outcome\n";
    }

    static String build(String version, String fingerprint, String device, String nativeReport, Map<String, String> gpu,
                        String session) {
        StringBuilder out = new StringBuilder();
        out.append("Sons of Sparta PC for Android: device diagnostics\n");
        out.append("Shared by hand from Recovery tools; the app sends nothing itself.\n\n");
        section(out, "port", "version " + version + "\nbuild " + fingerprint + "\n");
        section(out, "device", device);
        section(out, "native checks (page size, CPU features, address space, storage)", nativeReport);
        section(out, "graphics (last run)", gpuSection(gpu));
        section(out, "last game session", session);
        return bound(scrub(out.toString()));
    }

    private static void section(StringBuilder out, String name, String body) {
        out.append("== ").append(name).append(" ==\n");
        out.append(body == null || body.trim().isEmpty() ? "not available\n" : body.trim() + "\n");
        out.append('\n');
    }

    /** Cut on a line boundary below MAX_BYTES of UTF-8, with a marker. */
    static String bound(String text) {
        if (text.getBytes(StandardCharsets.UTF_8).length <= MAX_BYTES) return text;
        int budget = MAX_BYTES - TRUNCATED.length() - 1;
        StringBuilder out = new StringBuilder();
        int used = 0;
        for (String line : text.split("\n", -1)) {
            int size = line.getBytes(StandardCharsets.UTF_8).length + 1;
            if (used + size > budget) break;
            out.append(line).append('\n');
            used += size;
        }
        return out.append(TRUNCATED).append('\n').toString();
    }
}
