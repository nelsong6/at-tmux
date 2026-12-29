# shellnames.py FILE...: rename tmux command words in regress shell scripts. A tmux call is a
# variable naming the program ($TMUX, $OUTER, ${TMUX2}, "$TEST_TMUX" ...), its global flags,
# then the command, which runs to the first unquoted ; | & ) or the line's end (tmux's own \;
# separators continue it). Comments are left alone. Env: ROOT, LANGC.
import os, re, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import names

names.BS = chr(92)
CALL = re.compile(r'"?\$\{?(TMUX[A-Z0-9_]*|TEST_TMUX|OUTER[A-Z0-9_]*|INNER[A-Z0-9_]*|DST|SRC|T[0-9]|IDLE|AT|SECOND|THIRD)\}?"?(?![\w])')
ARGFLAGS = {'-L', '-S', '-f', '-T'}

def end_of_call(line, i):
    q = None
    while i < len(line):
        c = line[i]
        if q:
            if c == q:
                q = None
        elif c in '\'"':
            # a quote with no partner on the line closes an outer quote: the call ends
            if line.find(c, i + 1) < 0:
                return i
            q = c
        elif c == '\\' and i + 1 < len(line):
            i += 1
        elif c in ';|&)`':
            return i
        i += 1
    return i

def fix_line(line):
    if line.lstrip().startswith('#'):
        return line
    out, pos = [], 0
    for m in CALL.finditer(line):
        if m.start() < pos:
            continue
        j = m.end()
        # global flags and variables standing for them ($FNULL)
        while True:
            k = re.match(r'\s+(\S+)', line[j:])
            if not k:
                break
            w = k.group(1)
            if w in ARGFLAGS:
                k2 = re.match(r'\s+\S+\s+\S+', line[j:])
                j += k2.end() if k2 else k.end()
                continue
            if (w.startswith('-') and not w.startswith('--')) or re.fullmatch(r'"?\$\{?[A-Z_]+\}?"?', w):
                j += k.end()
                continue
            break
        e = end_of_call(line, j)
        out.append(line[pos:j])
        out.append(names.rename_all(line[j:e], True))
        pos = e
    out.append(line[pos:])
    return ''.join(out)

for p in sys.argv[1:]:
    raw = open(p, encoding='utf-8', newline='').read()
    new = ''.join(fix_line(l) for l in raw.splitlines(keepends=True))
    if new != raw:
        open(p, 'w', encoding='utf-8', newline='').write(new)
        print('changed', p)
