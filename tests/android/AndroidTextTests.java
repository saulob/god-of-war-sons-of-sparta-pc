// SPDX-License-Identifier: GPL-2.0-or-later
// Headless tests of the Android screens' language (AndroidText). Run by AndroidDiagnosticsTests.
package io.github.sonsofspartapc;

import java.io.File;
import java.io.IOException;
import java.util.Map;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

final class AndroidTextTests {
    private AndroidTextTests() {}

    private static void check(boolean ok, String what) {
        AndroidDiagnosticsTests.check(ok, "android text: " + what);
    }

    static void run(File dir) throws IOException {
        if (!dir.mkdirs()) throw new IOException("cannot create " + dir);
        launcherLanguageRule();
        savedLanguage(dir);
        translations();
        formats();
        installText();
        links();
    }

    private static void launcherLanguageRule() {
        check(AndroidText.forLocale("pt", "BR") == AndroidText.PORTUGUESE_BRAZIL,
                "a pt-BR system puts the Android screens in Portuguese (Brazil), as the launcher");
        check(AndroidText.forLocale("pt", "PT") == AndroidText.ENGLISH && AndroidText.forLocale("en", "BR") == AndroidText.ENGLISH,
                "Portugal's Portuguese and English in Brazil stay English, as the launcher");
        check(AndroidText.forLocale("", "") == AndroidText.ENGLISH && AndroidText.forLocale(null, null) == AndroidText.ENGLISH,
                "an unknown locale is English");
    }

    private static void savedLanguage(File dir) throws IOException {
        java.util.Locale us = java.util.Locale.US, brazil = new java.util.Locale("pt", "BR");
        check(AndroidText.fromSettings("launcher_language = brazilian_portuguese\n", us) == AndroidText.PORTUGUESE_BRAZIL,
                "a saved Portuguese (Brazil) wins over an English system");
        check(AndroidText.fromSettings("launcher_language = english\n", brazil) == AndroidText.ENGLISH,
                "a saved English wins over a pt-BR system");
        check(AndroidText.fromSettings("launcher_language = system\n", brazil) == AndroidText.PORTUGUESE_BRAZIL &&
                AndroidText.fromSettings("launcher_language = system\n", us) == AndroidText.ENGLISH,
                "a saved System language follows the system locale");
        check(AndroidText.fromSettings("", brazil) == AndroidText.ENGLISH &&
                AndroidText.fromSettings("show_fps = 1\n", brazil) == AndroidText.ENGLISH,
                "no choice yet is English, even on a pt-BR system");
        check(AndroidText.fromSettings("launcher_language = klingon\n", brazil) == AndroidText.ENGLISH,
                "an unknown value is English");

        File files = new File(dir, "files");
        File settings = AndroidText.settingsFile(files);
        check(settings.getPath().endsWith(new File(new File(new File("game"), "user"), "sons_of_sparta.ini").getPath()),
                "the Android screens read the launcher's settings file");
        java.util.Locale saved = java.util.Locale.getDefault();
        try {
            java.util.Locale.setDefault(brazil);
            check(AndroidText.of(files) == AndroidText.ENGLISH, "no settings file yet: English on a pt-BR system");
            if (!settings.getParentFile().mkdirs()) throw new IOException("cannot create " + settings.getParent());
            java.nio.file.Files.write(settings.toPath(),
                    "show_fps = 1\r\nlauncher_language = english\r\n".getBytes(java.nio.charset.StandardCharsets.UTF_8));
            check(AndroidText.of(files) == AndroidText.ENGLISH, "the saved English is read from the file (CRLF too)");
            java.util.Locale.setDefault(us);
            java.nio.file.Files.write(settings.toPath(),
                    "launcher_language = brazilian_portuguese\n".getBytes(java.nio.charset.StandardCharsets.UTF_8));
            check(AndroidText.of(files) == AndroidText.PORTUGUESE_BRAZIL, "a change in the launcher applies to the next screen");
        } finally {
            java.util.Locale.setDefault(saved);
        }
    }

    private static void translations() {
        AndroidText pt = AndroidText.PORTUGUESE_BRAZIL;
        check("Resume".equals(AndroidText.ENGLISH.t("Resume")), "English is the key itself");
        check("Continuar".equals(pt.t("Resume")) && "Sair do jogo".equals(pt.t("Exit Game"))
                && "Ocultar teclado".equals(pt.t("Hide keyboard")) && "Opacidade".equals(pt.t("Opacity")),
                "the game menu, Exit Game and Hide keyboard are translated");
        check("No such text".equals(pt.t("No such text")), "untranslated text stays English");
        for (Map.Entry<String, String> row : AndroidText.portugueseBrazilTable().entrySet()) {
            check(!row.getValue().isEmpty(), "every row has a translation: " + row.getKey());
        }
    }

    private static void links() {
        for (String url : new String[] {"https://github.com/saulob", "https://github.com/sponsors/saulob",
                "https://github.com/saulob/god-of-war-sons-of-sparta-pc/releases/tag/v0.3.0", "https://example.org?x=1#top"}) {
            check(LinkTarget.isWebLink(url), "an https page opens: " + url);
        }
        for (String url : new String[] {null, "", "https://", "https:///x", "http://github.com", "file:///data/log.txt",
                "/data/user/0/app/files/sos_android_001.log", "intent://x#Intent;end", "javascript:alert(1)",
                "https://github.com/a b", "https://trusted.example@evil.example/", "https://github.com/é",
                "https://github.com/\n", "https://" + "a".repeat(LinkTarget.MAX_LENGTH)}) {
            check(!LinkTarget.isWebLink(url), "not opened as a web link: " + url);
        }
        AndroidText pt = AndroidText.PORTUGUESE_BRAZIL;
        for (String key : new String[] {"Link not opened", "No browser or app on this device can open this link.",
                "This address cannot be opened on Android.", "Copy link", "Link copied", "Close"}) {
            check(!key.equals(pt.t(key)) && key.equals(AndroidText.ENGLISH.t(key)), "the link error is translated: " + key);
        }
        for (String removed : new String[] {"Stop game", "Stop the game?", "Unsaved progress is lost."}) {
            check(!AndroidText.portugueseBrazilTable().containsKey(removed), "the removed Stop game text is gone: " + removed);
        }
    }

    private static final Pattern FORMAT = Pattern.compile("%(?:\\d+\\$)?[-#+ 0,(]*\\d*(?:\\.\\d+)?[a-zA-Z%]");

    private static String specifiers(String text) {
        StringBuilder out = new StringBuilder();
        Matcher m = FORMAT.matcher(text);
        while (m.find()) out.append(m.group()).append(' ');
        return out.toString();
    }

    /** A translated format string takes the same arguments in the same order, so String.format cannot throw. */
    private static void formats() {
        for (Map.Entry<String, String> row : AndroidText.portugueseBrazilTable().entrySet()) {
            check(specifiers(row.getKey()).equals(specifiers(row.getValue())), "same format arguments: " + row.getKey());
        }
    }

    private static void installText() {
        InstallProgress progress = new InstallProgress();
        progress.stage(1, null);
        progress.source("CUSA57767");
        String english = progress.text("Import PKG", 61_000);
        check(english.contains("Stage 1 of 7: Reading game metadata") && english.contains("Game: CUSA57767")
                && english.endsWith("Elapsed: 1:01"), "the English progress is unchanged");
        String portuguese = progress.text("Importar PKG", 61_000, AndroidText.PORTUGUESE_BRAZIL);
        check(portuguese.contains("Etapa 1 de 7: Lendo os metadados do jogo") && portuguese.contains("Jogo: CUSA57767")
                && portuguese.endsWith("Decorrido: 1:01"), "the progress follows the launcher's language");
        check(progress.text(NativeOperation.OP_IMPORT_PKG, 61_000, AndroidText.PORTUGUESE_BRAZIL).startsWith("Importar PKG\n")
                && InstallProgress.finished(NativeOperation.OP_IMPORT_FOLDER, "Instalado", 5_000, AndroidText.PORTUGUESE_BRAZIL)
                .startsWith("Importar pasta do jogo\n"), "the operation name too");
        check(InstallProgress.finished("Importar PKG", "Instalado", 5_000, AndroidText.PORTUGUESE_BRAZIL)
                .contains("Resultado: Instalado\nTempo: 0:05"), "and so does its result");
        check("Cancelado; a instalação anterior não foi alterada".equals(NativeOperation.installHeadline(
                NativeOperation.Outcome.CANCELLED, "", AndroidText.PORTUGUESE_BRAZIL)), "the install headline too");
    }
}
