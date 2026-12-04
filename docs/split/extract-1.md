# The extraction from the final head (extract-1, TMUX-304, ORD-23)

The split's last step (docs/split/progress.md on `ord-23-split`, "The split's last step") run on
the code that goes to the cutover: at-tmux `ord-23-names-replicant`, the split's crates with the
renames and the replicant set, the language at-protocol `ord-23-names-replicant` c2cbf7b. This
branch, `ord-23-extract`, is off that head and carries `ord-23-split`'s `extract.py` and
`extract-linux.sh` (the replicant head had an older `extract.py` and no `extract-linux.sh`),
fixed for what they met.

    python -I docs/split/extract.py --repo D:/repos/at-tmux --head <head>
        --language <at-protocol checkout>/gen/rust --out D:/agents/build/at-tmux-extract
        --history --build

It needs `git filter-repo` on PATH (a pip install into a scratch folder, its folder on
PYTHONPATH and its `bin` on PATH: `python -I` ignores PYTHONPATH, but filter-repo's launcher,
started by the script, reads it).

## What differed from the split's proof

- **filter-repo lost files at merges** (serious until fixed: platform didn't build). The
  renames' branch took the split's crates in by merges (`Merge ord-23-split 647fd64a`,
  `Merge ord-23-split c4717250`) whose first parent, the renames' side, touches no platform
  file. Filtered to platform's paths, that first parent became an ancestor of the second, and
  filter-repo's default drops such a parent together with the changes the merge carried
  against it: platform's `Cargo.toml`, `lib.rs` and `ordos-build/Cargo.toml` never appeared
  in its history. `--no-ff` keeps them (`--prune-degenerate never` does too, but keeps every
  empty upstream merge: flight 272 commits). The script now also refuses any repo whose
  filtered head isn't the head's files, path for path and blob for blob (`same_as_head`).
- **The language by a relative path.** Every Cargo.toml named the given folder by its absolute
  path, which the stand-alone commit then carried. It now names `../language/gen/rust`, and
  the script copies the language's `gen/` there, beside the repos, where ordos/language's
  checkout will sit until the pieces name it by tag.
- **The renames themselves moved nothing the script reads**: every stand-alone edit
  (ordos-build's helper, each build.rs, the entry's workspace) found its text, and every file
  at the head landed in exactly one repo. 58 files are no piece's and stay in ordos/sessions
  (37 on the split's proof): the 21 more are `docs/names/` (the renames' record and scripts,
  two `__pycache__/*.pyc` among them, committed by the renames).
- **Commits are the configured git identity's** (Nelson's on this PC), not `split@localhost`,
  since these are the commits the organization's repos will carry.
- **Not on the replicant head, then brought over:** `tests/regress.rs`, the entry's regress
  runner (e5abae1d on `ord-23-split`, with its build.rs and Cargo.toml lines), which matched
  CTest on both systems. Every other commit of `ord-23-split` after the merge base reached the
  replicant head by content (the libevent socketpair, the start environment, the carried
  waits). On the hub's word it is cherry-picked onto `ord-23-names-replicant` f8a5f675 as
  c90f03c9; build.rs conflicted only where the head had added the nouns' union, and both stay.
  Its table still matches: CMakeLists.txt, regress/win32-stage.cmake and regress/win32-run.sh
  are unchanged since e5abae1d, `regress/` holds the same file names, the table's 74 entries
  each name a script that exists, and the Linux list is read from `regress/` when it runs.
  Compiled (`cargo build -j 4 --tests`), not run: its first run is the entry's, after the
  cutover.

## The first files of the five new repos

platform, flight, roles, requests and move each get one more commit after the stand-alone
one: the piece's README with how it fits, building and testing, releases and licence; an
AGENTS.md; `.gitignore` (`/target/`); an empty `[workspace]` in a single crate's Cargo.toml
(platform has its own workspace already); and the Cargo.lock its build wrote. Its CI is its
topics in infra-bootstrap's `tofu/forgejo-repositories.tf` (the `mq-25-ordos-moves` branch
declares the five with `anvil-cargo`, `anvil-sets`, `ci-release`, `ci-rust`, `release-module`,
`rust-test-linux`, `rust-test-windows`): a crate repo of ours with those suites holds no
workflow of its own (buildinfo, cluster), and the rust toolchain is the suites' pinned stable
without a `rust-toolchain.toml`, as at-tmux has none. The licence is COPYING (ISC), which every
repo takes.

Their neighbours stay by path (`../platform`, `../language/gen/rust`) until each has released,
so the suites can't build a new repo on its own before then: platform first (it names nothing
of ours), its first tag, then the others by tag in the extraction order.

## What has run

See TMUX-304's comments for each run's last lines.
