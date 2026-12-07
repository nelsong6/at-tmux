# The landed world's proof build (ORD-45, ORD-73)

One `--locked` release build of the live mains (ix/launcher with ix/ix's Cargo.lock) on upstairspc,
in a warm folder, stopped at once if it turns cold (Nelson's rule: nothing builds without a warm cache).

- `proof-build.ps1`: run on upstairspc in its desktop session (the hub's `remote-build.ps1 -Pc upstairspc`,
  with `CARGO_TARGET_DIR` named in the command so remote-build leaves it alone). It fetches ix/launcher and
  ix/ix main into `D:\agents\ord45-final`, builds in `D:\agents\ci-suites\hub-builds\launcher\change-b-build`
  under the desktop's CARGO_HOME (the folder the branch-heads run filled: 1,207 crates), `-j 8`, and logs to
  `D:\agents\ord45-final\warm.log`.
- The watchdog: it reads `D:\agents\ord45-final\must-fresh.txt` and ends cargo's own process tree at the
  first `Compiling` of a package on it, printing Cargo's Dirty reason. Make the list with `mustfresh.py
  <earlier lock> <live lock> <out>` (it imports `locktree.py`): a package must be fresh only if it is in
  both locks at the same version and source with an identical whole dependency tree below it. Same name
  and version alone is too coarse: in the live lock wgpu-hal gains windows 0.54 (a feature some new world
  crate switches on), which is a unit the folder never held, not a cold cache (no Dirty line). The earlier
  lock is `D:\agents\ord45-b\launcher\Cargo.lock`; regenerate the list whenever the live lock moves.
- browser-test's Linux driver is skipped (it is leaving the world; no cold fill): a do-nothing
  `cargo-zigbuild.exe` (`fn main() {}`, built by one rustc call into `D:\agents\ord45-final\stub`) comes
  first on PATH, and a placeholder sits where the kept folder's driver would be, which assemble copies.
  The proof's output carries no real driver and is never published.
- music-core's model: CI's finished `music-core-<key>` made folder is seeded (its key is content only).

`land-push.sh` pushed each landing commit to its repo's org (the push that branch protection refused;
the hub then moved the mains to the `ord-45-land` branches it left).
