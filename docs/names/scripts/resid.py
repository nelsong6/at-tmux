import os, re, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import names
full = {e[0] for e in names.entries() if e[0] and e[2]} | {'setw', 'showw', 'movew', 'swapw', 'selectw', 'neww', 'splitw', 'killp', 'selectp', 'run-shell', 'if-shell'}
pat = re.compile(r'(?<![\w@/.-])(' + '|'.join(sorted(map(re.escape, full), key=len, reverse=True)) + r')(?![\w-])')
for p in sys.argv[1:]:
    for i, line in enumerate(open(p, encoding='utf-8', errors='replace'), 1):
        s = line.strip()
        if s.startswith(('/*', '*', '//', '#include')) or re.match(r'\.(name|alias|noun|verb) = ', s):
            continue
        for lit in re.findall(r'"((?:[^"\\n]|\.)*)"', line) if p.endswith('.c') else [line]:
            hits = pat.findall(lit)
            if hits:
                print(f'{p}:{i}: {sorted(set(hits))}')
                break
