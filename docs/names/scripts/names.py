# names.py: rename tmux command words to ordos's noun and verb in tmux command text.
# Import with ROOT set (the at-tmux tree, after step 2: every entry has .noun and .verb).
import glob, os, re

ROOT = os.environ['ROOT']

def entries():
    out = []
    for p in sorted(glob.glob(f'{ROOT}/**/*.c', recursive=True)):
        if '/target/' in p.replace('\\', '/') or '/dep/' in p.replace('\\', '/'):
            continue
        s = open(p, encoding='utf-8', errors='replace').read()
        for m in re.finditer(r'const struct (cmd_entry|command_entry) [a-z_]+ = \{(.*?)\n\};', s, re.S):
            b = m.group(2)
            g = lambda f: (re.search(r'\.' + f + r' = "([^"]+)"', b) or [None, None])[1]
            out.append((g('name'), g('alias'), g('noun'), g('verb')))
    return out

NEW = {}        # old word -> new words
for name, alias, noun, verb in entries():
    if name and noun and verb:
        NEW[name] = f'{noun} {verb}'
        if alias:
            NEW[alias] = f'{noun} {verb}'
NEW['toggle-session-bar'] = 'bar toggle session'
NEW['toggle-window-bar'] = 'bar toggle tab'
for w in ('set-window-option', 'setw'):
    NEW[w] = 'option set -w'
for w in ('show-window-options', 'showw'):
    NEW[w] = 'option show -w'
# Each noun's verbs, so text already in the new names is left (names-4).
VERBS = {}
for name, alias, noun, verb in entries():
    if noun and verb:
        VERBS.setdefault(noun, set()).add(verb)
VERBS.setdefault('channel', set()).update({'signal', 'lock', 'unlock'})
VERBS.setdefault('bar', set()).add('toggle')
# wait-for's flags are verbs of their own
WAIT = {'-S': 'channel signal', '-L': 'channel lock', '-U': 'channel unlock'}
# Command aliases of ours named like a command: invoked by that name they are the
# alias (as today, not renamed); move-window given arguments is tmux's own.
ALIAS_NAMED_LIKE = {'move-window', 'play-sound'}

OPTIONS = {
    'keep-alive-window': 'keep-alive-tab', 'renumber-windows': 'renumber-tabs',
    'status-window-bar': 'status-tab-bar', 'status-single-window': 'status-single-tab',
    'window-active-style': 'tab-active-style', 'window-size': 'tab-size',
    'window-style': 'tab-style',
    'window-status-activity-style': 'tab-status-activity-style',
    'window-status-bell-style': 'tab-status-bell-style',
    'window-status-current-format': 'tab-status-current-format',
    'window-status-current-style': 'tab-status-current-style',
    'window-status-format': 'tab-status-format',
    'window-status-last-style': 'tab-status-last-style',
    'window-status-separator': 'tab-status-separator',
    'window-status-style': 'tab-status-style',
    'session-window-changed': 'session-tab-changed', 'window-linked': 'tab-linked',
    'window-unlinked': 'tab-unlinked',
}
for name, alias, noun, verb in entries():
    if name and noun and verb:
        OPTIONS['after-' + name] = f'after-{noun}-{verb}'
OPTIONS['after-lock-server'] = 'after-ordos-lock'

FIELDS = []
lc = os.environ.get('LANGC')
if lc:
    for f in re.findall(r'X\(([a-z_0-9]+),', open(f'{lc}/at-fields.h').read()):
        if re.search(r'(^|_)windows?(_|$)', f):
            FIELDS.append(f)

def field_new(f):
    return '_'.join({'window': 'tab', 'windows': 'tabs'}.get(w, w) for w in f.split('_'))

WORD = re.compile(r'[A-Za-z0-9_-]+')

def rename_words(text):
    """Option and hook names, and format fields inside #{...}, in any text."""
    for old, new in OPTIONS.items():
        text = re.sub(r'(?<![\w-])' + re.escape(old) + r'(?![\w-])', new, text)
    if '#{' in text:
        for f in sorted(FIELDS, key=len, reverse=True):
            text = re.sub(r'(?<=[{?:,;!>=<&|])' + f + r'(?![\w])', field_new(f), text)
        text = text.replace('hook_window', 'hook_tab')
    return text

NAMES = None

LENIENT = False

def starts_command(text):
    """Whether text is a command: it starts with a command's name, or with an alias
    followed by a flag (so "new one now" and "send WaitMove" are prose)."""
    global NAMES
    if NAMES is None:
        NAMES = {e[0] for e in entries() if e[0]} | {'setw', 'showw'}
    m = re.match(r'\s*([A-Za-z][\w-]*)(\s+-|\s|$)', text)
    if m is None or m.group(1) not in NEW or m.group(1) in ALIAS_NAMED_LIKE:
        return False
    return LENIENT or m.group(1) in NAMES or m.group(2).strip() == '-'

BS = chr(92)

# After these commands' flags, the command they run: bind-key's after its key too.
SHAPES = {'key bind': ('NT', 1), 'command confirm': ('cpt', 0)}

def tokens(text):
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if c.isspace():
            j = i
            while j < n and text[j].isspace():
                j += 1
            yield 'space', text[i:j]; i = j
        elif c == BS and i + 1 < n and text[i + 1] == ';':
            yield 'sep', BS + ';'; i += 2
        elif c in '{;}':
            yield 'sep', c; i += 1
        elif c in '\'"':
            j = text.find(c, i + 1)
            if j < 0:
                yield 'quote', text[i:]; return
            yield 'quote', text[i:j + 1]; i = j + 1
        else:
            j = i
            while j < n and not text[j].isspace() and text[j] not in '{;}\'"':
                if text[j] == BS and j + 1 < n and text[j + 1] == ';':
                    break
                j += 1
            if j == i:
                j = i + 1
            yield 'word', text[i:j]; i = j

def rename(text, at_command=True):
    """Rename command words at command positions: the start (if at_command), after an
    unquoted { or ;, after bind-key's key and confirm-before's flags, and inside a
    quoted string that starts with a command."""
    toks = list(tokens(text))
    out = []
    cmd = at_command
    shape = None          # (flags taking an argument, words before the command)
    skip_arg = False
    k = 0
    while k < len(toks):
        kind, t = toks[k]
        k += 1
        if kind == 'space':
            out.append(t); continue
        if kind == 'sep':
            out.append(t); cmd = (t != '}'); shape = None; continue
        if shape is not None:
            argflags, before = shape
            if skip_arg:
                skip_arg = False
                if kind == 'quote' and starts_command(t[1:-1]):
                    t = t[0] + rename(t[1:-1]) + t[-1]
                out.append(t); continue
            if kind == 'word' and t.startswith('-') and t != '--' and len(t) > 1:
                if t[-1] in argflags:
                    skip_arg = True
                out.append(t); continue
            if kind == 'word' and t == '--':
                out.append(t); continue
            if before > 0:
                shape = (argflags, before - 1)
                out.append(t); continue
            shape = None
            cmd = True
        if kind == 'quote':
            inner = t[1:-1] if len(t) > 1 and t[-1] == t[0] else t[1:]
            close = t[-1] if len(t) > 1 and t[-1] == t[0] else ''
            if starts_command(inner):
                inner = rename(inner, True)
            out.append(t[0] + inner + close)
            cmd = False
            continue
        w = t
        if not cmd:
            out.append(w); continue
        cmd = False
        if w in ('wait-for', 'wait'):
            j = k
            while j < len(toks) and toks[j][0] == 'space':
                j += 1
            if j < len(toks) and toks[j] == ('word', toks[j][1]) and toks[j][1] in WAIT:
                out.append(WAIT[toks[j][1]])
                k = j + 1
                if k < len(toks) and toks[k][0] == 'space':
                    k += 1
                    out.append(' ')
                continue
            out.append('channel wait'); continue
        if w in ALIAS_NAMED_LIKE:
            j = k
            while j < len(toks) and toks[j][0] == 'space':
                j += 1
            if w == 'move-window' and j < len(toks) and toks[j][0] == 'word' and toks[j][1].startswith('-'):
                out.append(NEW[w])
            else:
                out.append(w)
            continue
        # Already a noun and its verb (names-4: "menu open" isn't the alias menu).
        j = k
        while j < len(toks) and toks[j][0] == 'space':
            j += 1
        if j < len(toks) and toks[j][0] == 'word' and toks[j][1] in VERBS.get(w, ()):
            out.append(w)
            continue
        if w in NEW:
            out.append(NEW[w])
            if NEW[w] in SHAPES:
                shape = SHAPES[NEW[w]]
            continue
        out.append(w)
    return ''.join(out)

def rename_all(text, at_command=True):
    return rename_words(rename(text, at_command))
