"""Localization coverage of the port's own text (launcher, overlays, Android screens) in English and Portuguese (Brazil).

Fails on: player-visible English text without a Portuguese row, Android screens that set text without AndroidText.t,
rows whose placeholders differ, English rows with Portuguese text, duplicate rows that disagree, rows left in English,
and rows no source uses any more. Technical text that is never translated (proper names, identifiers, file formats) is
listed in tools/localization_allowlist.txt. Reads files only.
"""
import argparse
import glob
import os
import re
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))

CPP_SOURCES = [
    'launcher/*.cpp', 'launcher/*.h', 'launcher/trophies/*.cpp', 'launcher/trophies/*.h',
    'gpu/shim/dcp_overlay_generic.cpp', 'gpu/shim/dcp_trophy_overlay.cpp', 'gpu/shim/dcp_options_menu.h',
    'src/trophies/*.h', 'src/trophies/*.cpp', 'src/runtime_online.cpp', 'src/online/*.cpp', 'src/online/*.h',
    # The parts of trg-launcher this launcher draws; its shader pack and Xbox 360 pages are not used.
    'third_party/trg-launcher/src/launcher.cpp', 'third_party/trg-launcher/src/platform.cpp',
    'third_party/trg-launcher/src/download.cpp',
]
CPP_TABLE = 'launcher/localization/pt_br_ui_text.inc'
CPP_OWN_TABLE = 'launcher/localization/ui_text.cpp'
EXTRA_TABLES = ['src/trophies/trophy_notice_text.h']
JAVA_DIR = 'android/app/src/main/java/io/github/sonsofspartapc'
JAVA_TABLE = JAVA_DIR + '/AndroidText.java'
ALLOWLIST = 'tools/localization_allowlist.txt'

LITERAL = re.compile(r'"((?:[^"\\\n]|\\.)*)"')
SEQUENCE = re.compile(r'(?:(?:u8)?"(?:[^"\\\n]|\\.)*"\s*)+')
# Online sources build sentences around a value, translated whole where they are drawn.
COMPOSED_SOURCES = ('src/online/', 'src/runtime_online.cpp')
# Calls whose text arguments are drawn translated: Tr, the trg::Ui rows and cards (trg-launcher translates them), and any
# helper that takes the Ui first, as WarningText(ui, "...") does.
UI_CALL = re.compile(
    r'(?:\b(?:sos::)?(?:Tr|T|Translate|Notice)\s*\(|\bui(?:\.|->)(?:Heading|Paragraph|Help|ButtonRow|ConfirmRow|FolderRow|KeyBindRow|Row|'
    r'RowEmphasized|RowLeft|Info|Choice|Combo|Toggle|SliderInt|SliderFloat|InputText|StatusCard|Section|SetStatus|'
    r'AccentButton|ActionButton|Link|SponsorCard|Centered)\s*\(|\b[A-Z]\w*\s*\(\s*\*?ui\s*,)')
# ImGui widgets given English directly, without Tr.
RAW_IMGUI = re.compile(
    r'\bImGui::(?:Text|TextUnformatted|TextWrapped|TextColored|TextDisabled|BulletText|Button|SmallButton|Checkbox|'
    r'RadioButton|Selectable|MenuItem|BeginMenu|SetTooltip|CollapsingHeader|TreeNode)\s*\(')
# Functions that return a label, title or message for the screen.
TEXT_FUNCTION = re.compile(
    r'^[ \t]*(?:static\s+|inline\s+|constexpr\s+)*(?:const\s+char\s*\*|std::string|std::string_view)\s+'
    r'(?:\w+::)*(\w*(?:Text|Title|Label|Detail|Help|Message|Reason|Caption|Hint|Name|Card|Description|Summary))\s*\(',
    re.M)
# {"stored_value", "Shown label"}: a trg::Option, and Page{name, "blurb", ...}.
OPTION = re.compile(r'\{\s*"([a-z0-9_.:+-]*)"\s*,\s*((?:"(?:[^"\\\n]|\\.)*"\s*)+)\}')
PAGE = re.compile(r'return\s*\{\s*name\s*,\s*((?:"(?:[^"\\\n]|\\.)*"\s*)+),')
IDENTIFIER = re.compile(r'[a-z0-9_.:/\\%#@+-]*|[A-Z0-9_]+|##.*|[^A-Za-z]*')
PLACEHOLDER = re.compile(r'%(?:%|[-+ #0]*\d*(?:\.\d+)?(?:hh|h|ll|l|z|j|t)?[diouxXfFeEgGcspn])')
PORTUGUESE = re.compile(r'[ãõçáéíóúâêôà]|\b(?:não|você|está|também|configurações|jogo|controle)\b', re.I)
WORDS = re.compile(r'[A-Za-z]{2,}')


# Relative path -> text that replaces the file in --self-test; nothing is ever written.
OVERRIDES = {}


def relative_path(path):
    return os.path.relpath(path, ROOT).replace('\\', '/')


def content(path):
    if relative_path(path) in OVERRIDES:
        return OVERRIDES[relative_path(path)]
    with open(path, encoding='utf-8', errors='replace') as f:
        return f.read()


def read(relative):
    return content(os.path.join(ROOT, relative))


def unescape_cpp(text):
    out, i = [], 0
    while i < len(text):
        c = text[i]
        if c == '\\' and i + 1 < len(text):
            n = text[i + 1]
            if n == 'n': out.append('\n'); i += 2; continue
            if n == 't': out.append('\t'); i += 2; continue
            if n in '"\\\'': out.append(n); i += 2; continue
            if n == 'u' and re.fullmatch(r'[0-9a-fA-F]{4}', text[i + 2:i + 6]):
                out.append(chr(int(text[i + 2:i + 6], 16)).encode('utf-8').decode('latin-1')); i += 6; continue
            if n == 'x':
                j = i + 2
                while j < len(text) and j < i + 4 and text[j] in '0123456789abcdefABCDEF': j += 1
                out.append(chr(int(text[i + 2:j], 16))); i = j; continue
        out.append(c); i += 1
    raw = ''.join(out)
    try:
        return raw.encode('latin-1').decode('utf-8')
    except (UnicodeEncodeError, UnicodeDecodeError):
        return raw


def table_rows():
    """English -> list of (text, where) from every C++ table."""
    rows = {}
    tsv = read(CPP_TABLE)
    body = tsv[tsv.index('R"PTBR(') + 7: tsv.rindex(')PTBR"')]
    for number, line in enumerate(body.split('\n'), 1):
        if not line.strip():
            continue
        if line.count('\t') != 1:
            rows.setdefault('', []).append((line, f'{CPP_TABLE}:{number} (not English<TAB>text)'))
            continue
        english, text = line.split('\t')
        decode = lambda s: s.replace('\\n', '\n').replace('\\s', ' ').replace('\\t', '\t').replace('\\\\', '\\')
        rows.setdefault(decode(english), []).append((decode(text), f'{CPP_TABLE}:{number}'))
    own = read(CPP_OWN_TABLE)
    for m in re.finditer(r'if \(text == (?:"((?:[^"\\]|\\.)*)"|(k\w+))\)\s*return\s*((?:"(?:[^"\\]|\\.)*"\s*)+);', own):
        english = unescape_cpp(m.group(1)) if m.group(1) is not None else constant(m.group(2))
        if english is None:
            continue
        if m.group(2):
            CONSTANT_ROWS[english] = m.group(2)
        text = unescape_cpp(''.join(LITERAL.findall(m.group(3))))
        rows.setdefault(english, []).append((text, CPP_OWN_TABLE))
    for m in re.finditer(r'if \(text ==\s*((?:"(?:[^"\\]|\\.)*"\s*)+)\)\s*return\s*((?:"(?:[^"\\]|\\.)*"\s*)+);', own):
        english = unescape_cpp(''.join(LITERAL.findall(m.group(1))))
        text = unescape_cpp(''.join(LITERAL.findall(m.group(2))))
        if (text, CPP_OWN_TABLE) not in rows.get(english, []):
            rows.setdefault(english, []).append((text, CPP_OWN_TABLE))
    for extra in EXTRA_TABLES:
        source = read(extra)
        for m in re.finditer(r'\{\s*((?:"(?:[^"\\]|\\.)*"\s*)+),\s*((?:"(?:[^"\\]|\\.)*"\s*)+)\}', source):
            english = unescape_cpp(''.join(LITERAL.findall(m.group(1))))
            text = unescape_cpp(''.join(LITERAL.findall(m.group(2))))
            rows.setdefault(english, []).append((text, extra))
    return rows


_constants = None
CONSTANT_ROWS = {}


def constant(name):
    global _constants
    if _constants is None:
        _constants = {}
        header = read('launcher/localization/ui_text.h')
        for m in re.finditer(r'inline constexpr char (k\w+)\[\] =\s*((?:"(?:[^"\\]|\\.)*"\s*)+);', header):
            _constants[m.group(1)] = unescape_cpp(''.join(LITERAL.findall(m.group(2))))
    return _constants.get(name)


def java_rows():
    rows = {}
    source = read(JAVA_TABLE)
    for m in re.finditer(r'm\.put\(\s*((?:"(?:[^"\\]|\\.)*"\s*\+?\s*)+),\s*((?:"(?:[^"\\]|\\.)*"\s*\+?\s*)+)\);', source):
        english = unescape_cpp(''.join(LITERAL.findall(m.group(1))))
        text = unescape_cpp(''.join(LITERAL.findall(m.group(2))))
        rows.setdefault(english, []).append((text, JAVA_TABLE))
    return rows


def allowlist():
    """Text shown as it is in every language, and rows whose English is built at runtime ("built: ")."""
    allowed, built = set(), set()
    for line in read(ALLOWLIST).split('\n'):
        if line and not line.startswith('#'):
            line = line.replace('\\n', '\n')
            (built if line.startswith('built: ') else allowed).add(line[len('built: '):] if line.startswith('built: ') else line)
    return allowed, built


def files(patterns):
    found = []
    for pattern in patterns:
        found += sorted(glob.glob(os.path.join(ROOT, pattern)))
    return [f for f in found if '/localization/' not in f.replace('\\', '/')]


def visible(text, strict=True):
    """Text that reads as words to a player: not an identifier, path, format alone or symbol. A piece joined to other
    text (strict=False) may start in lower case."""
    if IDENTIFIER.fullmatch(text.strip()) or not WORDS.search(text):
        return False
    stripped = PLACEHOLDER.sub('', text).strip()
    return bool(stripped) and (not strict or bool(re.match(r'[A-Z(%\[]', text.lstrip())))


def call_arguments(source, open_paren):
    """The text from just after `(` to its matching `)`, or to the end of the statement."""
    depth, i = 1, open_paren + 1
    while i < len(source) and depth:
        c = source[i]
        if c == '"':
            m = LITERAL.match(source, i)
            i = m.end() if m else i + 1
            continue
        if c == "'":
            i = source.find("'", i + 1 if source[i + 1] != '\\' else i + 2) + 1 or len(source)
            continue
        depth += c == '('
        depth -= c == ')'
        if c == ';' and depth:
            break
        i += 1
    return source[open_paren + 1:i - 1]


def literals_of(arguments):
    """Each argument made only of string literals (joined as the compiler joins them); nested calls are left out."""
    out, depth, current, i = [], 0, '', 0
    while i < len(arguments):
        c = arguments[i]
        if c == '"':
            m = LITERAL.match(arguments, i)
            current += arguments[i:m.end()] if m else c
            i = m.end() if m else i + 1
            continue
        if c in '([{':
            depth += 1
        elif c in ')]}':
            depth -= 1
        elif c == ',' and depth == 0:
            out.append(current)
            current = ''
            i += 1
            continue
        current += c
        i += 1
    out.append(current)
    found = []
    for arg in out:
        arg = arg.strip()
        if arg and SEQUENCE.fullmatch(arg):
            found.append(unescape_cpp(''.join(LITERAL.findall(arg))))
        elif '?' in arg and ':' in arg and '(' not in arg:
            found += [unescape_cpp(''.join(LITERAL.findall(part))) for part in re.split(r'[?:]', arg)
                      if SEQUENCE.fullmatch(part.strip() or 'x')]
    return found


def function_bodies(source, pattern):
    for m in pattern.finditer(source):
        brace = source.find('{', m.end())
        semi = source.find(';', m.end())
        if brace < 0 or (0 <= semi < brace):
            continue
        depth, i = 0, brace
        while i < len(source):
            if source[i] == '"':
                lm = LITERAL.match(source, i)
                i = lm.end() if lm else i + 1
                continue
            depth += source[i] == '{'
            depth -= source[i] == '}'
            i += 1
            if depth == 0:
                break
        yield m.group(1), brace, source[brace:i]


def cpp_findings():
    """English drawn through the translation (text -> where) and English drawn as is."""
    translated, raw = {}, {}
    for path in files(CPP_SOURCES):
        source = content(path)
        relative = os.path.relpath(path, ROOT).replace('\\', '/')
        where = lambda at: f'{relative}:{source.count(chr(10), 0, at) + 1}'
        for m in UI_CALL.finditer(source):
            for text in literals_of(call_arguments(source, m.end() - 1 if source[m.end() - 1] == '(' else
                                                   source.index('(', m.start()))):
                if visible(text, strict=False):
                    translated.setdefault(text, where(m.start()))
        for m in RAW_IMGUI.finditer(source):
            arguments = literals_of(call_arguments(source, m.end() - 1))
            for text in arguments[:2]:
                if visible(text) and PLACEHOLDER.sub('', text).strip():
                    raw.setdefault(text, where(m.start()))
        for name, at, body in function_bodies(source, TEXT_FUNCTION):
            for r in re.finditer(r'\breturn\s+((?:"(?:[^"\\\n]|\\.)*"\s*)+);', body):
                text = unescape_cpp(''.join(LITERAL.findall(r.group(1))))
                if visible(text):
                    translated.setdefault(text, where(at + r.start()))
        for pattern in (OPTION, PAGE):
            for m in pattern.finditer(source):
                text = unescape_cpp(''.join(LITERAL.findall(m.group(m.lastindex))))
                if visible(text):
                    translated.setdefault(text, where(m.start()))
    return translated, raw


JAVA_SETTERS = re.compile(
    r'\.(?:setText|setTitle|setMessage|setHint|setContentDescription|setPositiveButton|setNegativeButton|'
    r'setNeutralButton|setContentTitle|setContentText|setTicker|setSubtitle|setError)\s*\(\s*"|'
    r'Toast\.makeText\([^,]+,\s*"|new NotificationChannel\([^,]+,\s*"|'
    r'\badd(?:Button|Action|GameAction)\(\s*\w+\s*,\s*"')


def java_findings(rows):
    missing, hardcoded = {}, {}
    for path in sorted(glob.glob(os.path.join(ROOT, JAVA_DIR, '*.java'))):
        relative = os.path.relpath(path, ROOT).replace('\\', '/')
        if relative == JAVA_TABLE:
            continue
        source = content(path)
        for m in re.finditer(r'(?:\.|(?<![\w.]))t\(\s*((?:"(?:[^"\\]|\\.)*"\s*\+?\s*)+)\)', source):
            english = unescape_cpp(''.join(LITERAL.findall(m.group(1))))
            if english not in rows:
                missing.setdefault(english, f'{relative}:{source.count(chr(10), 0, m.start()) + 1}')
        for m in JAVA_SETTERS.finditer(source):
            literal = LITERAL.match(source, m.end() - 1)
            if literal and visible(unescape_cpp(literal.group(1))):
                hardcoded.setdefault(unescape_cpp(literal.group(1)), f'{relative}:{source.count(chr(10), 0, m.start()) + 1}')
    return missing, hardcoded


def placeholders(text):
    return sorted(p for p in PLACEHOLDER.findall(text) if p != '%%')


def used_somewhere(english, corpus):
    if english in corpus:
        return True
    pieces = [p for p in re.split(r'%[-+ #0]*\d*(?:\.\d+)?(?:ll|l|z)?[sdufx]|\n', english) if len(p.strip()) >= 6]
    return bool(pieces) and all(p in corpus for p in pieces)


def corpus_text():
    parts = []
    patterns = ['launcher/**/*.cpp', 'launcher/**/*.h', 'gpu/shim/*.cpp', 'gpu/shim/*.h', 'src/*.c', 'src/*.cpp',
                'third_party/trg-launcher/src/*.cpp',
                'src/*.h', 'src/online/*.h', 'src/online/*.cpp', 'src/trophies/*.h', 'src/trophies/*.cpp', 'android/native/*.c', 'android/native/*.cpp', 'android/native/*.h', JAVA_DIR + '/*.java']
    for pattern in patterns:
        for path in glob.glob(os.path.join(ROOT, pattern), recursive=True):
            norm = path.replace('\\', '/')
            if '/localization/' in norm or norm.endswith('AndroidText.java') or norm.endswith('trophy_notice_text.h'):
                continue
            source = content(path)
            parts.append(' '.join(re.findall(r'\bk[A-Z]\w+', source)))
            # Literals joined the way the compiler joins them, so text split over lines is found whole.
            for m in SEQUENCE.finditer(source):
                parts.append(unescape_cpp(''.join(LITERAL.findall(m.group(0)))))
            for m in re.finditer(r'((?:"(?:[^"\\\n]|\\.)*"\s*\+\s*)+"(?:[^"\\\n]|\\.)*")', source):
                parts.append(unescape_cpp(''.join(LITERAL.findall(m.group(1)))))
    return '\x00'.join(parts)


def audit():
    """(problems as (kind, where, text), launcher row count, Android row count)."""
    rows, jrows, (allowed, built) = table_rows(), java_rows(), allowlist()
    problems = []

    def problem(kind, text, where):
        problems.append((kind, where, text))

    translated, raw = cpp_findings()
    for english, where in sorted(translated.items()):
        composed = where.startswith(COMPOSED_SOURCES) and any(english in row for row in rows)
        if english not in rows and english not in allowed and not composed:
            problem('launcher/overlay text without a Portuguese row', english, where)
    for english, where in sorted(raw.items()):
        if english not in allowed:
            problem('launcher/overlay text drawn without Tr', english, where)
    missing, hardcoded = java_findings(jrows)
    for english, where in sorted(missing.items()):
        if english not in allowed:
            problem('Android text without a Portuguese row', english, where)
    for english, where in sorted(hardcoded.items()):
        if english not in allowed:
            problem('Android text set without AndroidText.t', english, where)

    corpus = corpus_text()
    for table, name in ((rows, 'launcher'), (jrows, 'Android')):
        for english, texts in sorted(table.items()):
            where = texts[0][1]
            if english == '':
                for text, place in texts:
                    problem('malformed row', text, place)
                continue
            if len({t for t, _ in texts}) > 1:
                problem(f'{name} rows disagree', english, ', '.join(p for _, p in texts))
            for text, place in texts:
                if placeholders(text) != placeholders(english):
                    problem('placeholders differ', f'{english} -> {text}', place)
                if text == english and english not in allowed and len(WORDS.findall(english)) > 1:
                    problem('row left in English', english, place)
                if not text.strip():
                    problem('empty translation', english, place)
            if PORTUGUESE.search(english):
                problem('English row holds Portuguese', english, where)
            constant_name = CONSTANT_ROWS.get(english)
            used = (re.search(r'\b' + constant_name + r'\b', corpus) if constant_name
                    else used_somewhere(english, corpus))
            if english not in allowed and english not in built and not used:
                problem(f'{name} row no source uses', english, where)
    return problems, len(rows), len(jrows)


JAVA_SCREEN = JAVA_DIR + '/DevLauncherActivity.java'
OVERLAY = 'gpu/shim/dcp_overlay_generic.cpp'
# (name, file, text to find, replacement, problem kind expected; None = must add no problem).
MUTATIONS = [
    ('Android button set without AndroidText.t', JAVA_SCREEN, '.setPositiveButton(text.t("Run anyway"), ',
     '.setPositiveButton("Run anyway", ', 'Android text set without AndroidText.t'),
    ('Android row removed', JAVA_TABLE, 'm.put("Run anyway", "Executar mesmo assim");', '',
     'Android text without a Portuguese row'),
    ('Android row loses its placeholder', JAVA_TABLE, '"Driver importado: %s"', '"Driver importado"',
     'placeholders differ'),
    ('Android row left in English', JAVA_TABLE, '"Executar mesmo assim"', '"Run anyway"', 'row left in English'),
    ('Android row with Portuguese English', JAVA_TABLE, 'm.put("Run anyway",',
     'm.put("Configurações do jogo", "x");\n        m.put("Run anyway",', 'English row holds Portuguese'),
    ('Android row nothing uses', JAVA_TABLE, 'm.put("Run anyway",',
     'm.put("A sentence no screen shows", "Uma frase");\n        m.put("Run anyway",', 'Android row no source uses'),
    ('launcher row removed', CPP_TABLE, 'Detecting graphics cards...\tDetectando placas de vídeo...\n', '',
     'launcher/overlay text without a Portuguese row'),
    ('online notice row removed', CPP_TABLE, '%s wants to be your friend.\t%s quer ser seu amigo.\n', '',
     'launcher/overlay text without a Portuguese row'),
    ('overlay text drawn without Tr', OVERLAY, 'ImGui::TextUnformatted(sos::Tr(',
     'ImGui::Text("Waiting for the other player");\n    ImGui::TextUnformatted(sos::Tr(',
     'launcher/overlay text drawn without Tr'),
    ('launcher rows disagree', CPP_TABLE, 'Native (1080p)\tNativa (1080p)\n',
     'Native (1080p)\tNativa (1080p)\nNative (1080p)\tNativo (1080p)\n', 'launcher rows disagree'),
    ('log-only and diagnostic text', JAVA_SCREEN, '    private void developmentControls(LinearLayout column) {',
     '    private void diagnostics(TextView details) {\n        android.util.Log.i("sos", "Driver selection written to disk");\n'
     '        new StringBuilder().append("Vulkan instance created with layers");\n        details.setText("1.00");\n'
     '        details.setText("");\n    }\n\n    private void developmentControls(LinearLayout column) {', None),
    ('identifier and format text in the overlay', OVERLAY, 'ImGui::TextUnformatted(sos::Tr(',
     'ImGui::Text("%u / %u", 1u, 2u);\n    ImGui::Text("##sos_id");\n    ImGui::TextUnformatted(sos::Tr(', None),
]


def self_test():
    baseline = {(k, t) for k, _, t in audit()[0]}
    failures = 0
    for name, path, find, replace, expected in MUTATIONS:
        original = read(path)
        if original.count(find) != 1:
            print(f'FAIL  self-test {name}: anchor found {original.count(find)} times in {path}')
            failures += 1
            continue
        OVERRIDES[path] = original.replace(find, replace)
        try:
            added = {(k, t) for k, _, t in audit()[0]} - baseline
        finally:
            OVERRIDES.clear()
        kinds = {k for k, _ in added}
        ok = (expected in kinds) if expected else not added
        print(f'{"ok   " if ok else "FAIL "} self-test {name}: {sorted(added) if added else "no new problem"}')
        failures += not ok
    return 1 if failures else 0


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--list', action='store_true', help='print every finding, not only the counts')
    parser.add_argument('--self-test', action='store_true',
                        help='check that each problem kind is found in a mutated copy held in memory')
    args = parser.parse_args()
    sys.stdout.reconfigure(errors='backslashreplace')
    if args.self_test:
        return self_test()

    problems, rows, jrows = audit()
    kinds = {}
    for kind, where, text in problems:
        kinds.setdefault(kind, []).append((where, text))
    for kind, items in sorted(kinds.items()):
        print(f'FAIL  {kind}: {len(items)}')
        for where, text in (items if args.list else items[:5]):
            print(f'      {where}: {text!r}')
    print(f'localization: {rows} launcher rows, {jrows} Android rows, {len(problems)} problem(s)')
    return 1 if problems else 0


if __name__ == '__main__':
    sys.exit(main())
