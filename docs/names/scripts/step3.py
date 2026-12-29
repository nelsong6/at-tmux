# step3.py ROOT MAP: options and hooks that say window meaning tab get tab names; after-
# hooks get after-<noun>-<verb>; the old names go into options_other_names, so they are
# still read; every quoted use of an old name in the C becomes the new one.
import glob, re, sys

root, mapfile = sys.argv[1], sys.argv[2]

options = {
    'keep-alive-window': 'keep-alive-tab',
    'renumber-windows': 'renumber-tabs',
    'status-window-bar': 'status-tab-bar',
    'status-single-window': 'status-single-tab',
    'window-active-style': 'tab-active-style',
    'window-size': 'tab-size',
    'window-style': 'tab-style',
    'window-status-activity-style': 'tab-status-activity-style',
    'window-status-bell-style': 'tab-status-bell-style',
    'window-status-current-format': 'tab-status-current-format',
    'window-status-current-style': 'tab-status-current-style',
    'window-status-format': 'tab-status-format',
    'window-status-last-style': 'tab-status-last-style',
    'window-status-separator': 'tab-status-separator',
    'window-status-style': 'tab-status-style',
}
hooks = {
    'session-window-changed': 'session-tab-changed',
    'window-linked': 'tab-linked',
    'window-unlinked': 'tab-unlinked',
}
spoken = {}
for line in open(mapfile, encoding='utf-8'):
    today, becomes = line.rstrip('\n').split('\t')
    w = re.fullmatch(r'`([a-z-]+) ([a-z-]+)`', becomes)
    if w:
        spoken[today] = f'{w.group(1)}-{w.group(2)}'
spoken['lock-server'] = 'ordos-lock'

def read(p):
    raw = open(p, encoding='utf-8', newline='').read()
    return raw.replace('\r\n', '\n'), '\r\n' in raw

def write(p, s, crlf):
    open(p, 'w', encoding='utf-8', newline='').write(s.replace('\n', '\r\n') if crlf else s)

table = f'{root}/options-table.c'
s, crlf = read(table)
after = {}
for m in re.finditer(r'OPTIONS_TABLE_HOOK\("after-([a-z-]+)"', s):
    cmd = m.group(1)
    if cmd in spoken:
        after[f'after-{cmd}'] = f'after-{spoken[cmd]}'
renames = {**options, **hooks, **after}
for old, new in renames.items():
    n = s.count(f'"{old}"')
    if n != 1:
        sys.exit(f'options-table.c: "{old}" {n} times')
    s = s.replace(f'"{old}"', f'"{new}"')
mapping = ''.join(f'\t{{ "{o}", "{n}" }},\n' for o, n in renames.items())
anchor = '\t{ "pane-colors", "pane-colours" },\n'
assert s.count(anchor) == 1
s = s.replace(anchor, anchor + '\n\t/* What tmux called a window is a tab, and a hook after a\n'
              '\t * command is named by its noun and verb (ORD-23): the old names\n'
              '\t * are still read until they go. */\n' + mapping)
write(table, s, crlf)

files = [p for p in glob.glob(f'{root}/*.c') + glob.glob(f'{root}/*/*.c')
         if not p.replace('\\', '/').endswith('/options-table.c')
         and '/target/' not in p.replace('\\', '/') and '/dep/' not in p.replace('\\', '/')
         and not p.replace('\\', '/').endswith('cmd-parse.c')]
total = 0
for p in sorted(files):
    s, crlf = read(p)
    t = s
    for old, new in renames.items():
        t = t.replace(f'"{old}"', f'"{new}"')
    # at-tmux's own formats that say window (the language's fields wait for its step)
    t = t.replace('hook_window', 'hook_tab')
    t = t.replace('popup_window_status_line', 'popup_tab_status_line')
    if t != s:
        total += 1
        write(p, t, crlf)
        print('renamed in', p)
print(len(renames), 'names;', total, 'files besides the table')
