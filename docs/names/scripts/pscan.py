# pscan.py FILE...: lines of a proof that hold an old command name: a hyphenated one anywhere
# not right after a noun (a verb such as pane send-keys), or a short alias right after -L/-S and
# its argument, after Rep run/HostCmd/T and similar helpers, or at a quoted string's start.
import re, sys, os

here = os.path.dirname(os.path.abspath(__file__))
old = set(open(os.path.join(here, 'oldnames.txt')).read().split())
NOUNS = {'pane', 'tab', 'session', 'client', 'option', 'hook', 'key', 'buffer', 'message',
         'shell', 'command', 'channel', 'layout', 'environment', 'config', 'menu', 'popup',
         'palette', 'picker', 'sound', 'role', 'ordos', 'window', 'bar', 'flight', 'program',
         'replicant', 'strip', 'prompt', 'history'}
short = {w for w in old if '-' not in w}
WORD = re.compile(r"[A-Za-z][\w-]*")
for p in sys.argv[1:]:
    for no, line in enumerate(open(p, encoding='utf-8', errors='replace'), 1):
        ws = [(m.group(0), m.start()) for m in WORD.finditer(line)]
        hits = []
        for k, (w, at) in enumerate(ws):
            prev = ws[k - 1][0] if k else ''
            if w in old and '-' in w and prev not in NOUNS:
                hits.append(w)
            elif w in short and prev not in NOUNS:
                before = line[:at].rstrip()
                if re.search(r"(-[LS]\s*\S+|\brun\s+\S+|HostCmd|\bT|\bW|\bO|\bTx|\bInner|\bOuter|\bWorld|\bAt|['\"{;])$", before):
                    hits.append(w)
        if hits:
            print(f'{os.path.basename(p)}:{no}: {sorted(set(hits))} {line.strip()[:150]}')
