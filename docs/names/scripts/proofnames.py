# proofnames.py DIR: p11-replicant.ps1 and replicant.ps1 spoken to ordos by noun and verb
# (names-5, TMUX-298). Each rename is a substring with the count it must have; the replicant
# tool's own commands (replicant start, run, show, end, list) and `ordos move` stay.
import os, re, sys

d = sys.argv[1]


def apply(name, edits, regexes=()):
    p = os.path.join(d, name)
    raw = open(p, 'rb').read()
    crlf = b'\r\n' in raw
    s = raw.decode('utf-8').replace('\r\n', '\n')
    for old, new, count in edits:
        n = s.count(old)
        if n != count:
            print(f'{name}: {old!r} found {n}, expected {count}')
            continue
        s = s.replace(old, new)
    for pat, new, count in regexes:
        s, n = re.subn(pat, new, s)
        if n != count:
            print(f'{name}: /{pat}/ replaced {n}, expected {count}')
    if crlf:
        s = s.replace('\n', '\r\n')
    open(p, 'wb').write(s.encode('utf-8'))


apply('replicant.ps1', [
    ('-L $HostName kill-server', '-L $HostName ordos end', 1),
    ('& $Rep -L $HostName kill-server', '& $Rep -L $HostName ordos end', 0),
    ("new-session -d -s host -c $Root cmd.exe", "session new -d -s host -c $Root cmd.exe", 1),
    ("# new-session words>", "# session new words>", 1),
    ("Rep run $name run-shell -C '#{E:@at-programs-start}'", "Rep run $name shell run -C '#{E:@at-programs-start}'", 1),
])
# the second kill-server (Stop-Host) is the same text as End-Leftovers' after the first pass
apply('replicant.ps1', [('-L $HostName kill-server', '-L $HostName ordos end', 1)])

apply('p11-replicant.ps1', [
    ("`replicant run t1 list-sessions` answers", "`replicant run t1 session list` answers", 1),
    ("Rep run t1 list-sessions -F", "Rep run t1 session list -F", 2),
    ("(Rep run t3 list-sessions)", "(Rep run t3 session list)", 1),
    ("Rep run t1 list-processes -r go-standin", "Rep run t1 role processes -r go-standin", 1),
    ("HostCmd list-processes -r go-standin", "HostCmd role processes -r go-standin", 1),
    ("Rep run t1 list-roles", "Rep run t1 role list", 1),
    (" display -p ", " message show -p ", 22),
    ("Rep run $w set -g remain-on-exit on", "Rep run $w option set -g remain-on-exit on", 1),
    ("Rep run $w set -g monitor-activity on", "Rep run $w option set -g monitor-activity on", 1),
    ("Rep run $w set-hook -g ", "Rep run $w hook set -g ", 2),
    ("\"run-shell -C 'if -F ", "\"shell run -C 'shell if -F ", 2),
    ("{ set -g @p11-first-#{window_name} ", "{ option set -g @p11-first-#{tab_name} ", 2),
    ("wait-for -S p11-", "channel signal p11-", 3),
    ("#{window_name}", "#{tab_name}", 6),
    ("(run-shell expands #{tab_name}", "(shell run expands #{tab_name}", 1),
    ("new-window -d -P -F", "tab new -d -P -F", 3),
    (" wait-for p11-", " channel wait p11-", 3),
    (" show -gv ", " option show -gv ", 2),
    (" capture-pane -p ", " pane capture -p ", 4),
    (" send-keys -t ", " pane send-keys -t ", 4),
    ("HostCmd wait-for shown", "HostCmd channel wait shown", 1),
    ("-L $HostName wait-for -S shown", "-L $HostName channel signal shown", 1),
    ("#{window_id}", "#{tab_id}", 2),
    ("@('ordos -L t1 list-sessions', 2)", "@('ordos -L t1 session list', 2)", 1),
    ("-L t1 kill-server\", 2)", "-L t1 ordos end\", 2)", 1),
    ("@('replicant run t1 list-sessions', 0)", "@('replicant run t1 session list', 0)", 1),
    ("@('ordos -L at list-sessions', 0)", "@('ordos -L at session list', 0)", 1),
    ("-L $HostName kill-server", "-L $HostName ordos end", 1),
    ("Remove-Item Env:TMUX -ErrorAction SilentlyContinue",
     "Remove-Item Env:TMUX, Env:ORDOS, Env:ORDOS_PANE -ErrorAction SilentlyContinue", 1),
])
print('done')
