# linuxcheck.py ROOT OUTDIR LANGC: runs gcc -fsyntax-only in WSL over every C file build.rs
# compiles on Linux (CMakeLists' TMUX_SOURCES, TMUX_LINUX, LANGUAGE_SOURCES), with its Linux flags.
# Prints each file's diagnostics, less the four the WSL headers lack (progress.md).
import re, subprocess, sys

root, outdir, langc = sys.argv[1:4]

def wsl(p):
    p = p.replace('\\', '/')
    m = re.match(r'^([A-Za-z]):/(.*)$', p) or re.match(r'^/([a-z])/(.*)$', p)
    return f'/mnt/{m.group(1).lower()}/{m.group(2)}'

br = open(f'{root}/build.rs', encoding='utf-8').read()
cm = open(f'{root}/CMakeLists.txt', encoding='utf-8').read().replace('\r\n', '\n')
def rust_list(name):
    body = re.search(r'const ' + name + r': &\[&str\] = &\[(.*?)\];', br, re.S).group(1)
    return re.findall(r'"([^"]+)"', body)
start = cm.index('set(TMUX_SOURCES\n')
body = cm[start + len('set(TMUX_SOURCES\n'):]
body = body[:body.index('\n)')]
files = [l.split('#')[0].strip() for l in body.splitlines()]
files = [f for f in files if f] + rust_list('TMUX_LINUX') + rust_list('LANGUAGE_SOURCES')

if len(sys.argv) > 4:
    only = set(sys.argv[4:])
    files = [f for f in files if f in only]
r = wsl(root)
inc = ['', 'include', 'platform/include', 'roles/include', 'window/include', 'platform',
       'platform/compat', 'dep/libevent/include', 'dep/libevent/linux', 'dep/utf8proc',
       'dep/logline/c', 'dep/at-protocol/include']
flags = [f'-I{r}/{i}'.rstrip('/') for i in inc] + [f'-I{wsl(outdir)}', f'-I{wsl(langc)}',
         '-include', f'{r}/config/linux.h', '-DTMUX_BUILTIN_TERMINFO', '-DUTF8PROC_STATIC',
         '-DTMUX_NO_MAIN', '-std=gnu99', '-Werror=implicit-function-declaration',
         '-fsyntax-only']
known = ('strlcpy', 'strlcat', 'closefrom', 'SYS_pidfd_getfd')
import os
here = os.path.dirname(os.path.abspath(__file__))
NL = chr(10)
with open(os.path.join(here, 'lc.sh'), 'w', newline=NL) as fh:
    fh.write('cd /tmp' + NL)
    for f in files:
        fh.write(f'echo "=== {f}"; nice gcc {" ".join(flags)} {r}/{f} 2>&1' + NL)
out = subprocess.run(['wsl.exe', '-e', 'sh', wsl(os.path.join(here, 'lc.sh'))],
                     capture_output=True, text=True).stdout
bad = 0
current = None
for line in out.splitlines():
    if line.startswith('=== '):
        current = line[4:]
        continue
    if ('error' in line or 'warning: implicit' in line) and not any(k in line for k in known) and not line.startswith('cc1: some warnings'):
        print(current, '|', line)
        bad += 1
print(f'{len(files)} files checked, {bad} error lines')
