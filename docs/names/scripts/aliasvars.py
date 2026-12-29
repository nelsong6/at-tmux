# aliasvars.py FILE...: a tmux short alias (attach, new, show, run, set, display) given to
# tmux through a variable or helper ($TMUX attach, "$EXE" -L$TEST_SOCKET attach, T show) is
# named by noun and verb (names-4, TMUX-297). Read every changed line after running it.
# Env: ROOT (the at-tmux tree).
import os, re, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import names

ALIASES = {w for w in names.NEW if '-' not in w}
PAT = re.compile(r'(\$\{?[A-Za-z_0-9]+\}?"?|\$1|"\$@"|\bT)\s+((?:-\S+\s+|"?\$[A-Z_]+"?\s+)*)('
                 + '|'.join(sorted(map(re.escape, ALIASES), key=len, reverse=True))
                 + r')(?=[\s\'";)]|$)')
NOT_TMUX = {'$PS', '$POWERSHELL_EXE', '$SHELL', '$COMSPEC'}
# Prose that looks like a call: a message naming a variable before a word.
SKIP = {('conf-crlf.sh', 113), ('win32-endsession.ps1', 32)}

for p in sys.argv[1:]:
    raw = open(p, encoding='utf-8', newline='').read()
    lines = raw.split('\n')
    changed = False
    for i, line in enumerate(lines):
        if line.strip().startswith('#') or (os.path.basename(p), i + 1) in SKIP:
            continue
        for m in reversed([m for m in PAT.finditer(line) if m.group(1) not in NOT_TMUX]):
            word = m.group(3)
            after = line[m.end(3):].split()
            if after and after[0] in names.VERBS.get(word, ()):
                continue
            line = line[:m.start(3)] + names.NEW[word] + line[m.end(3):]
            changed = True
        lines[i] = line
    if changed:
        open(p, 'w', encoding='utf-8', newline='').write('\n'.join(lines))
        print('changed', p)
