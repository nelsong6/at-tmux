# printfconf.py FILE...: config text a regress script writes with printf ('set -g a\nset -g b\n')
# names set as option set at the start of each line it writes (names-4, TMUX-297).
import re, sys

BS = chr(92)
LINE_START = '(?P<pre>printf ' + "['" + '"]|' + re.escape(BS + 'n') + ')set (?=-)'
PAT = re.compile(LINE_START)

for p in sys.argv[1:]:
    raw = open(p, encoding='utf-8', newline='').read()
    out = []
    for line in raw.split('\n'):
        if 'printf' in line and not line.lstrip().startswith('#'):
            line = PAT.sub(lambda m: m.group('pre') + 'option set ', line)
        out.append(line)
    new = '\n'.join(out)
    if new != raw:
        open(p, 'w', encoding='utf-8', newline='').write(new)
        print('changed', p)
