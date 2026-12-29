# What each C file takes from tmux.h beyond the public headers (ORD-23):
# python -I docs/split/uses.py <file>... (run from the repo root).
import re,sys
hdr=open('tmux.h',encoding='utf-8').read()
hdr=re.sub(r'/\*.*?\*/','',hdr,flags=re.S)
names=set(re.findall(r'\b([A-Za-z_]\w*)\s*\(',hdr))|set(re.findall(r'#define\s+(\w+)',hdr))|set(re.findall(r'\bstruct\s+(\w+)\s*\{',hdr))|set(re.findall(r'^extern[^;]*?\b(\w+)\s*(?:\[[^\]]*\])?;',hdr,re.M))
for body in re.findall(r'enum\s+\w*\s*\{([^}]*)\}',hdr,re.S): names|=set(re.findall(r'\b([A-Z_][A-Z0-9_]+)\b',body))
names|=set(re.findall(r'enum\s+(\w+)\s*\{',hdr))|set(re.findall(r'typedef[^;]*?\b(\w+)\s*;',hdr))
pub=''
import glob
for h in glob.glob('include/ordos/*.h')+glob.glob('platform/include/ordos/*.h')+['platform/include/compat.h']: pub+=open(h,encoding='utf-8').read()
pubn=set(re.findall(r'\b([A-Za-z_]\w*)\b',pub))
for f in sys.argv[1:]:
    s=open(f,encoding='utf-8',errors='replace').read()
    s=re.sub(r'/\*.*?\*/','',s,flags=re.S); s=re.sub(r'"(\.|[^"\\n])*"','""',s)
    s2=re.sub(r'(->|\.)\s*\w+',' ',s)
    own=set(re.findall(r'^(\w+)\s*\(',s,re.M))|set(re.findall(r'#define\s+(\w+)',s))|set(re.findall(r'struct\s+(\w+)\s*\{',s))
    used=sorted((set(re.findall(r'\b([A-Za-z_]\w*)\b',s2))&names)-own-pubn)
    print(f,len(used),used)
