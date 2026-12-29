# step4.py FILE...: rename command words (and option, hook and field names) in every C
# string literal of each file, or in the whole text of a non-C file (a tmux config).
# Env: ROOT, LANGC (for names.py).
import os, re, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import names

LIT = re.compile(r'"((?:[^"\\\n]|\\.)*)"')

def decode(s):
    # \\ becomes \x00 (a backslash in the text), \" a quote; other escapes stay as written
    return s.replace('\\\\', '\x00').replace('\\"', '"')

def encode(s):
    return s.replace('"', '\\"').replace('\x00', '\\\\')

def fix_literal(m):
    text = decode(m.group(1))
    if text.startswith('#include') or not text.strip():
        return m.group(0)
    m = re.match(r'([a-z][\w-]*)=(.*)$', text, re.S)
    if m and m.group(2).split(' ')[0] in names.NEW:
        # a command-alias value: name=command, its command named as the command is
        first = m.group(2).split(' ')[0]
        rest = names.rename_all(m.group(2)[len(first):], False)
        return '"' + encode(m.group(1) + '=' + names.NEW[first] + rest) + '"'
    new = names.rename_all(text, names.starts_command(text))
    return '"' + encode(new) + '"'

def c_file(path):
    raw = open(path, encoding='utf-8', newline='').read()
    out = []
    for line in raw.splitlines(keepends=True):
        stripped = line.lstrip()
        # comments and preprocessor lines are prose: docs are a later step
        if stripped.startswith(('#include', '/*', '*', '//')) or re.match(r'\.(name|alias|noun|verb) = ', stripped):
            out.append(line); continue
        out.append(LIT.sub(fix_literal, line))
    new = ''.join(out)
    if new != raw:
        open(path, 'w', encoding='utf-8', newline='').write(new)
        return True
    return False

def conf_file(path):
    raw = open(path, encoding='utf-8', newline='').read()
    out = []
    for line in raw.splitlines(keepends=True):
        if line.lstrip().startswith('#'):
            out.append(line); continue
        out.append(names.rename_all(line, True))
    new = ''.join(out)
    if new != raw:
        open(path, 'w', encoding='utf-8', newline='').write(new)
        return True
    return False

args = sys.argv[1:]
if args and args[0] == '--lenient':
    names.LENIENT = True
    args = args[1:]
for p in args:
    c = p.endswith(('.c', '.h'))
    names.BS = '\x00' if c else chr(92)   # in a decoded literal a backslash is \x00
    changed = c_file(p) if c else conf_file(p)
    print(('changed ' if changed else 'same    ') + p)
