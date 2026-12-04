# platform (ordos/platform)

The Windows layer (ConPTY, named pipes, jobs, the crash handler, the global keyboard hook), the
Linux and Mac keys, and compat/, tmux's portability shims. The bottom of the graph: it calls
nothing of ours above it (docs/split/interfaces.md 2.3).
