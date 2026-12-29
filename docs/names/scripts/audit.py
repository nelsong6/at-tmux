# The old names still sent, once the sessions code stops accepting them (ORD-23 step 7's
# audit). Reads code and config only (docs are step 8): every tool's ord-23-names branch
# (git grep, no checkout), at-tmux's names-only tree, the proofs, and the config chain.
# Prints markdown: by repo, file:line, what old name, and the line.
import os, re, subprocess, sys
sys.stdout.reconfigure(encoding="utf-8")
from collections import defaultdict

AT = sys.argv[1]            # at-tmux names-only tree
sys.path.insert(0, os.path.join(AT, 'docs/names/scripts'))
os.environ['ROOT'] = AT
import names

E = names.entries()
FULL = sorted({e[0] for e in E if e[0] and e[2]}, key=len, reverse=True)
ALIAS = sorted({e[1] for e in E if e[1] and e[2]}, key=len, reverse=True)
GENERIC = {'set', 'show', 'new', 'ls', 'if', 'run', 'bind', 'send', 'display', 'attach',
           'detach', 'last', 'next', 'has', 'source', 'rename', 'lock', 'wait', 'find',
           'menu', 'popup', 'refresh', 'clear', 'move', 'swap', 'link', 'kill', 'resize',
           'split', 'select', 'confirm', 'info', 'prev', 'unbind', 'lsk', 'pipe', 'list',
           'start', 'paste', 'save', 'load', 'copy', 'break', 'join', 'respawn', 'suspend',
           'choose', 'customize', 'clock', 'show-env', 'set-env'}
DISTINCT = [a for a in ALIAS if a not in GENERIC]
GEN = [a for a in ALIAS if a in GENERIC]
KEEP = {'move-window', 'play-sound', 'start-server', 'upgrade-server',
        'set-window-option', 'show-window-options'}   # alias names kept; retiring entries
FULL = [f for f in FULL if f not in KEEP]

NOUNS = {e[2] for e in E if e[2]} | {'bar'}
OPT = []
for line in open(os.path.join(AT, 'options-table.c'), encoding='utf-8'):
    m = re.match(r'\s*\{ "([a-z-]+)", "([a-z-]+)" \},', line)
    if m and ('window' in m.group(1) or m.group(1).startswith('after-')):
        OPT.append(m.group(1))
OPT = sorted(set(OPT), key=len, reverse=True)

W = r'(?<![\w@/.$-])'
P_FULL = re.compile(W + '(' + '|'.join(map(re.escape, FULL)) + r')(?![\w-])')
P_DIST = re.compile(W + '(' + '|'.join(map(re.escape, DISTINCT)) + r')(?![\w-])')
P_GEN = re.compile(r'(?:\btmux(?:\.exe)?|\$\{?TMUX\w*\}?|\bordos(?:\.exe)?|-L\s*\S+|-S\s*\S+|\\;|[{;])\s+(?:-\S+\s+)*('
                   + '|'.join(map(re.escape, GEN)) + r')(?=\s|$|["\'])')
P_FMT = re.compile(r'#\{[^}]*?(?<![-@\w])((?:\w+_)?windows?(?:_\w+)?)(?![-\w])')
P_OPT = re.compile(W + '(' + '|'.join(map(re.escape, OPT)) + r')(?![\w-])')
CODE = ('.c', '.h', '.go', '.rs', '.sh', '.ps1', '.psm1', '.conf', '.toml', '.json', '.py',
        '.lua', '.zsh', '.bash', '.cmd', '.bat', '.yaml', '.yml', '.tmux')

def comment(path, s):
    t = s.strip()
    if not t:
        return True
    if path.endswith(('.go', '.rs', '.c', '.h')) and t.startswith(('//', '/*', '*')):
        return True
    if path.endswith(('.sh', '.ps1', '.psm1', '.conf', '.toml', '.py', '.zsh', '.bash', '.yaml', '.yml', '.tmux')) and t.startswith('#'):
        return True
    if path.endswith(('.cmd', '.bat')) and t.lower().startswith(('rem ', '::')):
        return True
    return False

def hits(path, s):
    if comment(path, s):
        return []
    out = []
    for p, kind in ((P_FULL, 'cmd'), (P_DIST, 'alias'), (P_GEN, 'alias'), (P_OPT, 'option/hook')):
        for m in p.finditer(s):
            w = m.group(1)
            before = s[:m.start(1)].split()
            if kind == 'cmd' and before and before[-1].strip('{"' + chr(39)) in NOUNS:
                continue   # a verb that keeps its old word: pane send-keys
            if kind == 'alias' and w in NOUNS:
                continue   # a noun: menu open, popup open
            out.append((kind, w))
    for m in P_FMT.finditer(s):
        w = m.group(1)
        if 'window' in w and w not in ('window_shot',):
            out.append(('format', w))
    return out

def skip(path):
    p = path.replace('\\', '/')
    return ('/target/' in p or p.startswith('target/') or '/dep/' in p or p.startswith('dep/')
            or '/gen/' in p or p.startswith('gen/') or 'regress/conf/' in p
            or '/vendor/' in p or p.startswith('vendor/') or '/node_modules/' in p
            or 'docs/names/' in p or 'old-names-audit' in p)

found = defaultdict(list)   # source -> [(file, line, kinds, text)]

def scan_text(source, path, text):
    if skip(path) or not path.endswith(CODE):
        return
    for i, s in enumerate(text.splitlines(), 1):
        h = hits(path, s)
        if h:
            found[source].append((path, i, sorted({f'{k}:{n}' for k, n in h}), s.strip()[:120]))

def scan_branch(repo, ref, label):
    r = subprocess.run(['git', '-C', repo, 'ls-tree', '-r', '--name-only', ref],
                       capture_output=True, text=True, encoding='utf-8', errors='replace')
    for path in r.stdout.splitlines():
        if skip(path) or not path.endswith(CODE):
            continue
        t = subprocess.run(['git', '-C', repo, 'show', f'{ref}:{path}'], capture_output=True)
        scan_text(label, path, t.stdout.decode('utf-8', 'replace'))

def scan_dir(root, label):
    for d, dirs, files in os.walk(root):
        dirs[:] = [x for x in dirs if x not in ('.git', 'target', 'node_modules', '.claude')]
        for f in files:
            p = os.path.join(d, f)
            rel = os.path.relpath(p, root).replace('\\', '/')
            if skip(rel) or not rel.endswith(CODE):
                continue
            try:
                scan_text(label, rel, open(p, encoding='utf-8', errors='replace').read())
            except OSError:
                pass

for repo in sys.argv[2].split(','):
    scan_branch(f'D:/repos/{repo}', 'origin/ord-23-names', f'{repo}@ord-23-names')
scan_dir(AT, 'at-tmux@ord-23-names-only')
for label_dir in sys.argv[3:]:
    label, d = label_dir.split('=', 1)
    scan_dir(d, label)

print('# Old names still sent (ORD-23 step 7 audit)\n')
print('Generated by names-3\'s audit.py: code and config, comments and docs left out; `cmd` is a')
print('hyphenated command name, `alias` a short alias (the generic ones only after a tmux call),')
print('`format` a format naming window, `option/hook` an old option or hook name. A heuristic:')
print('read each line before changing it.\n')
print('| Source | Lines |\n| --- | --- |')
for src in sorted(found):
    print(f'| {src} | {len(found[src])} |')
for src in sorted(found):
    print(f'\n## {src} ({len(found[src])})\n')
    for path, i, kinds, text in found[src]:
        print(f'- `{path}:{i}` {", ".join(kinds)}: `{text.replace("`", "")}`')
