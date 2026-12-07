"""The packages a build in a warm folder must find Fresh: in both Cargo.lock files at the same version and
source, with an identical whole dependency tree below them (a change anywhere below, or an optional
dependency a feature switches on, makes a new unit the folder never held). One "name version" per line."""
import sys
import tomllib

from locktree import load, tree

old, new = load(sys.argv[1]), load(sys.argv[2])
out = []
for name, ps in new.items():
    for p in ps:
        if 'source' not in p:
            continue
        if tree(old, name, p['version']) == tree(new, name, p['version']) and tree(old, name, p['version']):
            out.append(f"{name} {p['version']}")
open(sys.argv[3], 'w', newline='\n').write('\n'.join(sorted(out)) + '\n')
print(f'{len(out)} packages must be fresh, of {sum(len(v) for v in new.values())}')
