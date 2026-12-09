# Working on ix/sessions

This is tmux's core, ported to C for the ix world (README.md, ORD-253).

- **Port, don't redesign** (kb conversion-port-only-onboarding-later):
  - The frozen Rust under `rust/` is the specification.
  - tmux's C (`git show 08956053^:<file>.c`) is a reference for idioms only.
  - A ported file's Rust is deleted in the change that ports it.
  - Differences are listed on the chunk's work package, not chased.
- **Copyright:** each C file opens with the copyright lines of the tmux files it descends from, then `ISC licence: see COPYING.`
- **No stranger gets in** (kb c-world-strangers-enforced). The OS is reached only through ix/platform. The world's shell is started by its role call (`SESSIONS_SHELL_ROLE`, ORD-109). A new way to reach outside is a decision, brought to Nelson through the hub.
- **The house rules** (kb c-world-zones-and-rules, c-world-errors-and-faults, c-world-memory-model):
  - every allocation goes through ix/base's allocator
  - a failing call returns `STATUS enum status` with a `struct error`
  - every non-static name starts `sessions_`, and macros and enumerators start `SESSIONS_`
  - static names are unique across `src/`, since the files share one unit
  - a switch over an enum lists every case, with no default
  - no pointer arithmetic: index instead
  - a file that reads bytes from outside (`src/wire.c`) is marked `// house: counter` and checks its size arithmetic with `ckd_*`
- **Headers under `include/sessions/`:** the suite's header check reaches only `include/*.h`. Check these by hand with c-checker, passing src's flags, before a push.
- **Building:**
  - Build with Ammon at 4 jobs on a PC in use.
  - Every test leaves nothing allocated. Process-wide tables live on `alloc_process()`, which the leak report lists as kept.
- **Never end a process by image name on any PC:** end only what you started, by the PID you recorded.
