# The split's measurement (ORD-23, ORD-25's script grown for the folders):
# python -I docs/split/measure.py [root] [out.json]
#
# For each piece: the core's calls into it by name (must reach 0), its calls into
# the core outside the public headers (include/ordos/, must reach 0), the
# private struct fields it touches (must reach 0) and whether it includes tmux.h.
# A function is a column-0 definition (tmux's style); a call is a name followed
# by "(", or a reference to a defined function without one (a callback).
import collections, json, os, re, sys

root = sys.argv[1] if len(sys.argv) > 1 else '.'
PIECES = ['platform', 'roles', 'move', 'requests', 'window', 'flight', 'defaults']
# Before a piece's files move into its folder, they are known by name.
FILES = {
    'roles': ['started.c', 'cmd-start-program.c', 'cmd-role.c', 'cmd-processes.c',
              'resident.c', 'listening.c', 'at-programs.c', 'at-defaults.c',
              'cmd-open-outside.c'],
    # server-upgrade.c is sessions' own part of the move and its encoding (step 4).
    'move': ['server-move.c', 'cmd-upgrade-server.c'],
    'requests': ['server-tool.c'],
    'window': ['tty-cells.c', 'tty-at.c', 'server-window.c', 'cmd-raise-window.c'],
    'flight': ['flight.c', 'key-trace.c', 'tty-record.c', 'cmd-key-trace.c'],
}
# Files known to reach past the public headers, reported apart (not in the
# counts): requests' adapter of the language's generated glue, whose header
# includes tmux.h, until the generator targets the public interface (the names
# phase; the hub's ruling, docs/split/progress.md).
KNOWN = {'requests/glue.c': "the language's generated glue includes tmux.h"}
SKIP = ('dep', 'regress', 'fuzz', 'tests', 'tools', 'target', 'src', 'wer', '.git',
        'docs', '.claude', 'include', 'logo', 'presentations', 'config')
KW = set('if for while switch return sizeof do else case defined __attribute__ '
         'typeof __typeof__ offsetof va_arg'.split())


def group(f):
    top = f.split('/')[0]
    if top in PIECES and '/' in f:
        return top
    for g, names in FILES.items():
        if f in names:
            return g
    if f.startswith('win32/') or f.startswith('osdep-') or f.startswith('compat/'):
        return 'platform'
    return 'core'


def strip(src):
    src = re.sub(r'/\*.*?\*/', lambda m: '\n' * m.group(0).count('\n'), src, flags=re.S)
    src = re.sub(r'//[^\n]*', '', src)
    src = re.sub(r'"(\\.|[^"\\\n])*"', '""', src)
    return re.sub(r"'(\\.|[^'\\\n])*'", "''", src)


def read(p):
    return strip(open(os.path.join(root, p), encoding='utf-8', errors='replace').read())


files = []
for dp, dn, fn in os.walk(root):
    rel = os.path.relpath(dp, root).replace(os.sep, '/')
    if rel.split('/')[0] in SKIP:
        dn[:] = []
        continue
    for f in fn:
        if f.endswith('.c'):
            files.append(f if rel == '.' else rel + '/' + f)

defs, static, text = {}, collections.defaultdict(set), {}
for f in files:
    s = read(f)
    text[f] = s
    lines = s.split('\n')
    for i, ln in enumerate(lines):
        m = re.match(r'^([A-Za-z_]\w*)\s*\(', ln)
        if not m or i == 0:
            continue
        prev = lines[i - 1].strip()
        if not prev or prev.endswith(';') or prev.endswith('}') or prev.startswith('#'):
            continue
        rest = '\n'.join(lines[i:i + 30])
        b, sc = rest.find('{'), rest.find(';')
        if b == -1 or (sc != -1 and sc < b) or m.group(1) in KW:
            continue
        (static[f].add if 'static' in prev.split() else
         (lambda n: defs.setdefault(n, f)))(m.group(1))

# The public interface: every name declared in include/ordos/.
public = set()
pubdir = os.path.join(root, 'include', 'ordos')
if os.path.isdir(pubdir):
    for h in os.listdir(pubdir):
        public |= set(re.findall(r'\b([A-Za-z_]\w*)\s*\(', read('include/ordos/' + h)))

# The core's private struct fields: those of structs tmux.h defines.
hdr = read('tmux.h')
fields = set()
for body in re.findall(r'^struct\s+\w+\s*\{(.*?)^\};', hdr, flags=re.S | re.M):
    for decl in body.split(';'):
        m = re.search(r'\**\s*\(?\*?\s*([A-Za-z_]\w*)\s*(\[[^\]]*\])?\s*(\)\s*\(.*)?$',
                      decl.strip(), flags=re.S)
        if m:
            fields.add(m.group(1))
pubfields = set()
if os.path.isdir(pubdir):
    for h in os.listdir(pubdir):
        for body in re.findall(r'struct\s+\w+\s*\{(.*?)\};', read('include/ordos/' + h), flags=re.S):
            pubfields |= set(re.findall(r'([A-Za-z_]\w*)\s*(?:\[[^\]]*\])?\s*;', body))
private_fields = fields - pubfields

calls = collections.defaultdict(lambda: collections.defaultdict(set))
for f, s in text.items():
    fg = group(f)
    # A member (x->fatal, .exec = ...) is a field, not a call or reference.
    s = re.sub(r'(->|\.)\s*[A-Za-z_]\w*', ' ', s)
    for name in set(re.findall(r'\b([A-Za-z_]\w*)\b', s)):
        if name in KW or name in static[f]:
            continue
        df = defs.get(name)
        if df is None or df == f:
            continue
        tg = group(df)
        if tg != fg:
            calls[fg][tg].add(name)

report = {}
for p in PIECES:
    known = [f for f in files if group(f) == p and f in KNOWN]
    pfiles = [f for f in files if group(f) == p and f not in KNOWN]
    into_core = calls[p].get('core', set())
    reach = set()
    includes = []
    # Fields of the piece's own structs (in its .c and .h files) are its own.
    own = set()
    srcs = [text[f] for f in pfiles]
    for dp, dn, fn in os.walk(os.path.join(root, p)):
        srcs += [read(os.path.relpath(os.path.join(dp, h), root)) for h in fn
                 if h.endswith('.h')]
    for src in srcs:
        for body in re.findall(r'struct\s+\w+\s*\{(.*?)\}', src, flags=re.S):
            own |= set(re.findall(r'([A-Za-z_]\w*)\s*(?:\[[^\]]*\])?\s*[;,]', body))
    for f in pfiles:
        reach |= (set(re.findall(r'(?:->|\.)\s*([A-Za-z_]\w*)', text[f]))
                  & private_fields) - own
        if re.search(r'#include\s+"tmux\.h"', open(os.path.join(root, f), encoding='utf-8',
                                                     errors='replace').read()):
            includes.append(f)
    report[p] = {
        'files': pfiles,
        'core_calls_it': sorted(calls['core'].get(p, set())),
        'it_calls_core_private': sorted(into_core - public),
        'it_calls_core_public': sorted(into_core & public),
        'it_calls_pieces': {q: sorted(v) for q, v in calls[p].items() if q != 'core'},
        'struct_fields': sorted(reach),
        'includes_tmux_h': includes,
        'known_reaches': known,
    }
    for f in known:
        print('%-9s known reach: %s (%s)' % (p, f, KNOWN[f]))
    print('%-9s core->it %3d  it->core private %3d public %3d  fields %3d  tmux.h %d  pieces %s'
          % (p, len(report[p]['core_calls_it']), len(report[p]['it_calls_core_private']),
             len(report[p]['it_calls_core_public']), len(reach), len(includes),
             {q: len(v) for q, v in report[p]['it_calls_pieces'].items()}))
if len(sys.argv) > 2:
    json.dump(report, open(sys.argv[2], 'w'), indent=1)
