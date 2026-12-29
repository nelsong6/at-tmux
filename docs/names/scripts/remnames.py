# remnames.py FILE...: what shellnames.py left in the regress scripts once the old names go
# (names-4, TMUX-297). On top of shellnames.py's tmux calls:
# - calls through a script's own helpers that pass their words to tmux (run, low, ...),
#   found from the script's own definitions, and $SHELL_TMUX inside quoted hook text;
# - a quoted string that is a command (after any of tmux's global flags), unless it is
#   the text of fail/echo/printf's message or a grep pattern;
# - lines of a here-document that are commands (config text, a control client's input);
# - inside #{...}, a variable with window for tab in its words, and old option names.
# A heuristic like the audit: every changed line is read before it is committed.
# Env: ROOT (the at-tmux tree).
import os, re, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import names
import shellnames

MESSAGE = {'fail', 'echo', 'fail_row', 'grep', 'die', 'skip', 'log', 'note', 'printf'}
GLOBAL = re.compile(r'(\s*(-f\S*|-[LS]\s+\S+|-[NuvD2]+)\s+)*')


def helpers(text):
    """Shell functions whose body passes "$@" to a tmux variable."""
    out = set()
    for m in re.finditer(r'^\s*([a-z_][a-z0-9_]*)\s*\(\)\s*\{?(.*)$', text, re.M):
        body = text[m.end():m.end() + 300] if not m.group(2).strip() else m.group(2)
        if re.search(r'\$\{?(TMUX[A-Z0-9_]*|TEST_TMUX|OUTER[A-Z0-9_]*)\}?"?[^\n]*"\$@"', body):
            out.add(m.group(1))
    return out


def field(word):
    if word.startswith('@'):
        return word
    if word in names.OPTIONS:
        return names.OPTIONS[word]
    if '_' not in word:
        return word
    parts = [{'window': 'tab', 'windows': 'tabs'}.get(p, p) for p in word.split('_')]
    return '_'.join(parts)


def formats(line):
    out, i, depth = [], 0, 0
    while i < len(line):
        if line.startswith('#{', i):
            depth += 1
            out.append('#{')
            i += 2
        elif depth and line[i] == '}':
            depth -= 1
            out.append('}')
            i += 1
        elif depth and re.match(r'[\w@-]', line[i]):
            m = re.match(r'[\w@-]+', line[i:])
            out.append(field(m.group(0)))
            i += m.end()
        else:
            out.append(line[i])
            i += 1
    return ''.join(out)


ENGLISH = {'if', 'set', 'run', 'send', 'wait', 'last', 'next', 'prev', 'info', 'has',
           'kill', 'lock', 'source', 'display', 'attach', 'menu', 'popup', 'bind', 'unbind',
           'new', 'start', 'show', 'list', 'load', 'save', 'copy', 'paste', 'pipe', 'clear',
           'confirm', 'detach', 'find', 'join', 'move', 'break', 'link', 'unlink', 'rename',
           'resize', 'respawn', 'rotate', 'select', 'split', 'swap', 'switch', 'suspend'}


def command_text(inner):
    """inner renamed if it is a command after any global flags, or an alias's
    name=command, else None."""
    m = re.match(r'([A-Za-z][\w-]*)=(.*)$', inner, re.S)
    if m and names.starts_command(m.group(2)):
        return m.group(1) + '=' + names.rename_all(m.group(2), True)
    g = GLOBAL.match(inner)
    head, rest = inner[:g.end()], inner[g.end():]
    if not names.starts_command(rest):
        return None
    return head + names.rename_all(rest, True)


def quoted(line):
    out, i = [], 0
    for m in re.finditer(r"'[^']*'|\"(?:[^\"\\]|\\.)*\"", line):
        before = line[:m.start()].rstrip().split()
        prev = before[-1] if before else ''
        out.append(line[i:m.start()])
        t = m.group(0)
        new = None
        if prev not in MESSAGE and '|' not in prev:
            new = command_text(t[1:-1])
        out.append(t if new is None else t[0] + new + t[-1])
        i = m.end()
    out.append(line[i:])
    return ''.join(out)


def fix(path):
    raw = open(path, encoding='utf-8', newline='').read()
    calls = helpers(raw)
    extra = '|'.join(sorted(calls))
    pat = r'"?\$\{?(TMUX[A-Z0-9_]*|SHELL_TMUX|TEST_TMUX|OUTER[A-Z0-9_]*|INNER[A-Z0-9_]*|DST|SRC|T[0-9]|IDLE|AT|SECOND|THIRD)\}?"?(?![\w])'
    if extra:
        pat = r'(?:' + pat + r'|(?<![\w$-])(?:' + extra + r')(?=\s))'
    shellnames.CALL = re.compile(pat)
    lines = raw.splitlines(keepends=True)
    out, here = [], None
    for line in lines:
        body = line.rstrip('\r\n')
        end = line[len(body):]
        if here is not None:
            if body.strip() == here:
                here = None
            elif not body.lstrip().startswith('#'):
                # A bare short alias (a control client's "neww") is a command; a
                # shell or PowerShell word ("if ($i ...)") is not.
                first = (body.split() or [''])[0]
                names.LENIENT = first not in ENGLISH and '(' not in body
                if names.starts_command(body.lstrip()):
                    lead = body[:len(body) - len(body.lstrip())]
                    body = lead + names.rename_all(body.lstrip(), True)
                names.LENIENT = False
                body = shellnames.fix_line(body)
                body = quoted(body)
                body = formats(body)
            out.append(body + end)
            continue
        m = re.search(r'<<-?\s*[\'"]?([A-Za-z_]+)[\'"]?', body)
        if not body.lstrip().startswith('#'):
            body = shellnames.fix_line(body)
            body = quoted(body)
            body = formats(body)
        if m:
            here = m.group(1)
        out.append(body + end)
    new = ''.join(out)
    if new != raw:
        open(path, 'w', encoding='utf-8', newline='').write(new)
        print('changed', path)


for p in sys.argv[1:]:
    fix(p)
