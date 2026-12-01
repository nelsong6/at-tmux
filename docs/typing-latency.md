# Typing latency budget

Typing is the canary: anything that blocks anywhere in at-home shows up first as a key
that's late to the screen. The standard is a fighting game's: every step between the
key and the pixel is named, measured or sourced, and owned, so no delay is lived with
without being accounted for (Nelson, ATC-200). This file is that accounting for
nelsonlaptop, where it was first done, and the method for the other PCs.

Each stage has what it is, its number, how the number was got, and whether we can change
it. "Measured" means on this machine with the method given; "sourced" means a vendor or
published figure; "unknown" means nobody has measured it yet and says what would.

## The chain on nelsonlaptop

| # | Stage | Number | How it was got | Ours to change |
| --- | --- | --- | --- | --- |
| 1 | Key switch to the keyboard controller (matrix scan, debounce) | unknown | Needs a hardware probe or a high-speed camera on the key; the built-in keyboard is `Standard PS/2 Keyboard` (`ACPI\1025171E`), scanned by Acer's embedded controller firmware | No (firmware) |
| 2 | Keyboard controller to Windows | interrupt, no poll interval | PS/2 (i8042) raises an interrupt per scancode; there is no USB polling stage | No |
| 3 | Windows' input stack to at-terminal | unknown | at-tmux's keyboard hook stamps the press (key-trace `pressed`); a raw-input timestamp in at-terminal would split it | Partly (at-terminal) |
| 4 | at-terminal and its tmux client to the tmux server reading the key | 2 ms median, 7 ms p90, 23 ms p99, 36 ms worst | key-trace `read`, 128 keys typed in real use, 2026-11-26; tmux, its client and at-terminal were all idle in a 15-minute stack sample, so the tail is a hand-off, not work | Yes |
| 5 | tmux into the pane's console, the program's answer, and back to tmux | 2 ms median, 5 ms p90, 14 ms p99, 25 ms worst | key-trace `answered` minus `read`, same 128 keys. Split on 2026-11-26: ConPTY alone round-trips a key in 0.2 ms median, 5 ms worst (a host program driving a pseudoconsole directly); at-claude handles a key in 0.7 ms median, 2.5 ms worst in a 2.1 MB conversation; tmux's pane plumbing measured 1-2 ms with Nagle's algorithm on or off (TMUX-253, rejected) | Yes (tmux, the program) |
| 6 | tmux's output arriving at at-terminal to its frame drawn | late frames 12-21 ms, one 98 ms, at a 5.6 ms refresh | at-terminal's `late frames` log (ATT-35): output past a refresh plus 4 ms, first minute on v0.1.29, 2026-11-26. Not yet split into waiting and drawing, and not counted against all frames | Yes |
| 7 | Windows' compositor (DWM) to scanout | up to one refresh | Laptop panel 180 Hz: up to 5.6 ms; external 4K: 60 Hz, up to 16.7 ms (`Win32_VideoController.CurrentRefreshRate`) | Partly (fullscreen/flip mode) |
| 8 | Panel pixel response | unknown | Panel model's datasheet | No |

## What was in the way, and what fixed it (2026-11-24 to 26)

- **tmux's thread blocked 350-960 ms, ~15 times a minute:** Windows power-throttled the
  windowless server (TMUX-251, opted out), and naming each pane's program snapshotted every
  process on the machine per pane (TMUX-132, a job per pane). Before that, a done-sound
  checked a NAS path on the same thread (SES-227).
- **at-claude:** every key rewrote each row holding an emoji, ~2,400 bytes for ~12 (#242);
  the message box re-wrapped the whole draft many times a frame (composer #3); input was
  polled every 10 ms (#243, ultraviolet's wait on the console); throttling (#238).
- **at-terminal:** a keystroke's frame waited up to a refresh for the frame thread's tick,
  then blocked the input thread presenting in Fifo with two frames queued (ATT-34); a
  redraw for output always waited for the next frame slot (ATT-35).
- **Memory:** builds on the laptop crash for lack of it (14-16 Claude Code processes at
  ~400 MB each, C: nearly full capping the page file). Stopping idle sessions' Claude Code
  was rejected to keep every session on the phone (ATC-211).

## Still to account for

- **Stage 6:** split late frames into waiting for a frame slot and drawing, and count all
  frames so the late share is known.
- **at-claude's slow redraws:** each logged `slow view` now carries the CPU the window used
  (ATC-204), which says whether a slow one was the window's work or waiting on the CPU.
- **Stages 3, 1 and 8:** a raw-input timestamp in at-terminal; the keyboard's scan rate and
  the panel's response time, from the hardware's documentation or a camera.

## The live checks

- **Stages 4 and 5:** at-tmux's key trace times both on every key (TMUX-252) and logs any
  key whose pane answers more than 25 ms after it went down. `tmux key-trace` lists the
  last 128 keys with each stage's time; `search logs "to be answered" --app tmux` finds
  every key that left the budget, on any PC.
- **The program's share:** at-claude logs `slow key`, `slow update` and `slow view` with
  the CPU it used (ATC-204); `search logs "slow key" --app at-claude`.
- **Stage 6:** at-terminal logs `late frames` at most once a second (ATT-35);
  `search logs "late frames" --app at-terminal`.

Every alarm is set from this budget, not a round number; when a stage's measured range
changes here, its alarm moves with it.
