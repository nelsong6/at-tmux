# Assembly scripts (PLAN section 5)

The set that moved this workspace into the piece repos (ORD-45, 2026-12-06) was made with these,
run from a Windows checkout with Git Bash, Python 3.11+ and rustfmt:

1. `python assemble.py <this rust folder> <out>`: each crate written standalone for its repo
   (workspace inheritance resolved, the pieces named by repository alone, tests off for the
   landing, formatted), into `<out>/<repo>/`; the entry into `<out>/ordos/entry/`.
2. `bash branches.sh <out> [--push]`: each piece repo's `ord-45-assembly` branch, its default
   branch with the C removed and the crate laid in. ordos's own branch is kept by hand (its
   entry/ is copied from `<out>/ordos/entry/`).

One-off tooling for the conversion's landing, not a house tool; it goes with this workspace.
