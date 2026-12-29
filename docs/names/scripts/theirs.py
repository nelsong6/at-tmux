# theirs.py FILE...: each conflict hunk resolved to the incoming side (replicant-docs), the
# merged lines around it kept.
import sys

for p in sys.argv[1:]:
    raw = open(p, 'rb').read().decode('utf-8', errors='surrogateescape')
    out, i, lines = [], 0, raw.split('\n')
    state = None
    for line in lines:
        bare = line.rstrip('\r')
        if bare.startswith('<<<<<<< '):
            state = 'ours'
            continue
        if state == 'ours' and bare == '=======':
            state = 'theirs'
            continue
        if state == 'theirs' and bare.startswith('>>>>>>> '):
            state = None
            continue
        if state == 'ours':
            continue
        out.append(line)
    open(p, 'wb').write('\n'.join(out).encode('utf-8', errors='surrogateescape'))
    print(p, 'ok')
