# twelve.py DIR: the twelve proofs' lines that came from ord-23-replicant-docs, spoken to ordos
# by noun and verb, and their panes' variables ordos's (names-5, TMUX-298). Every replacement
# is exact text; the count each file has is printed for reading.
import os, sys

d = sys.argv[1]
FILES = ['capture-stuck.ps1', 'p1-lifetimes.ps1', 'p10-host-protocol.ps1', 'p1h-colours.ps1',
         'p2-programs.ps1', 'p3-tools.ps1', 'p4-claude.ps1', 'p5-moves.ps1', 'p7-menu.ps1',
         'p7a-workonapp.ps1', 'p8-ready.ps1', 'p9-environment.ps1']
EVERY = [
    ('"@set TMUX=`r`n@', '"@set ORDOS=`r`n@set ORDOS_PANE=`r`n@'),
    (' attach -t primary`r`n"', ' session attach -t primary`r`n"'),
    ('Remove-Item Env:TMUX -ErrorAction', 'Remove-Item Env:TMUX, Env:ORDOS, Env:ORDOS_PANE -ErrorAction'),
    ("foreach ($v in 'TMUX', ", "foreach ($v in 'TMUX', 'ORDOS', 'ORDOS_PANE', "),
    ('TMUX cleared so attach is allowed', 'ORDOS cleared so attach is allowed'),
    ('Ord list-clients ', 'Ord client list '),
    ('Ord select-window ', 'Ord tab select '),
    ('Ord kill-server', 'Ord ordos end'),
    ('Ord send-keys ', 'Ord pane send-keys '),
    ('Ord display -p ', 'Ord message show -p '),
    ('Ord new-window ', 'Ord tab new '),
    ('Ord show -gv ', 'Ord option show -gv '),
    ('Ord start-program -R --', 'Ord role start -R --'),
    ('Ord wait-for -S feed-outbox | ForEach-Object { "    wait-for -S: $_" }',
     'Ord channel signal feed-outbox | ForEach-Object { "    channel signal: $_" }'),
]
ONE = {
    'capture-stuck.ps1': [
        ("'run', $World, 'list-sessions')", "'run', $World, 'session', 'list')"),
        ('"list-sessions answered (exit', '"session list answered (exit'),
        ('"list-sessions: NO ANSWER in 10 s"', '"session list: NO ANSWER in 10 s"'),
    ],
    'p4-claude.ps1': [
        ('"@`"$Exe`" display -p `"$format`"', '"@`"$Exe`" message show -p `"$format`"'),
        ('"@echo TMUX_PANE=%TMUX_PANE% >>', '"@echo ORDOS_PANE=%ORDOS_PANE% >>'),
    ],
    'p1h-colours.ps1': [('echo TMUX=%TMUX% &', 'echo ORDOS=%ORDOS% &')],
    'p1-lifetimes.ps1': [("long-lived console child; kill-pane ends the", "long-lived console child; pane kill ends the")],
    'p7-menu.ps1': [("`wait-for -S feed-outbox` in the world (here `replicant run p7m wait-for -S feed-outbox`)",
                     "`channel signal feed-outbox` in the world (here `replicant run p7m channel signal feed-outbox`)")],
    'p9-environment.ps1': [("# Commands are today's (set-environment); the names phase makes them `environment set`.",
                            "# Commands are by noun and verb (`environment set`).")],
}
for f in FILES:
    p = os.path.join(d, f)
    s = open(p, 'rb').read().decode('utf-8', errors='surrogateescape')
    said = []
    for old, new in EVERY + ONE.get(f, []):
        n = s.count(old)
        if n:
            s = s.replace(old, new)
            said.append(f'{n}x {old[:40]}')
        elif (old, new) in ONE.get(f, []):
            said.append(f'MISSING {old[:50]}')
    open(p, 'wb').write(s.encode('utf-8', errors='surrogateescape'))
    print(f, '|', '; '.join(said))
