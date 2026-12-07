"""Compare one package's whole dependency tree between two Cargo.lock files: what differs below it."""
import sys
import tomllib


def load(path):
    with open(path, 'rb') as f:
        data = tomllib.load(f)
    pk = {}
    for p in data['package']:
        pk.setdefault(p['name'], []).append(p)
    return pk


def resolve(pk, dep):
    # A lock dependency is "name", "name version" or "name version (source)".
    parts = dep.split(' ')
    cands = pk.get(parts[0], [])
    if len(parts) > 1:
        cands = [p for p in cands if p['version'] == parts[1]]
    return cands[0] if cands else None


def tree(pk, name, version):
    seen = {}
    todo = [p for p in pk.get(name, []) if p['version'] == version]
    while todo:
        p = todo.pop()
        key = (p['name'], p['version'])
        if key in seen:
            continue
        seen[key] = p.get('source', 'path').split('#')[-1][:12]
        for d in p.get('dependencies', []):
            q = resolve(pk, d)
            if q:
                todo.append(q)
    return seen


if __name__ == '__main__':
    old, new = load(sys.argv[1]), load(sys.argv[2])
    name, version = sys.argv[3], sys.argv[4]
    a, b = tree(old, name, version), tree(new, name, version)
    print(f'{name} {version}: {len(a)} packages below it before, {len(b)} now')
    for k in sorted(set(a) | set(b)):
        if a.get(k) != b.get(k):
            print(' ', k, a.get(k, '-'), '->', b.get(k, '-'))
