import re,sys,collections
src='/home/claude/slrr-vm/src/'
files={}
def lines(f):
    if f not in files: files[f]=open(src+f).read().split('\n')
    return files[f]
rows=[l.rstrip('\n').split('\t') for l in open('/tmp/claude-0/natives.tsv')]
out=[]
for key,orig in rows:
    first=orig.split('+')[0]
    f,ln=first.split(':'); ln=int(ln)
    L=lines(f)
    text='\n'.join(L[ln-1:ln+400])
    # find lambda start: '[' ... '](' ... ')' ... '{'
    m=re.search(r'\[[^\]]*\]\s*\(([^)]*)\)\s*(->\s*[\w:]+\s*)?\{',text)
    if not m:
        out.append((key,orig,'?','no-lambda',0,'')); continue
    params=[p.strip().split()[-1].lstrip('&*') if p.strip() and len(p.strip().split())>1 else '' for p in m.group(1).split(',')]
    i=m.end(); depth=1
    while depth and i<len(text):
        c=text[i]
        if c=='{': depth+=1
        elif c=='}': depth-=1
        i+=1
    body=text[m.end():i-1]
    stmts=body.count(';')
    used=[p for p in params[1:] if p and re.search(r'\b'+re.escape(p)+r'\b',body)]
    vmused = params and params[0] and re.search(r'\b'+re.escape(params[0])+r'\b',body)
    calls=re.findall(r'\b([A-Za-z_]\w*)\s*\(',body)
    calls=[c for c in calls if c not in ('if','for','while','return','sizeof','switch')]
    kind='real'
    if not used and not vmused and stmts<=2: kind='TRIVIAL'
    elif stmts<=1 and not calls: kind='const?'
    out.append((key,orig,kind,stmts,len(body),' '.join(body.split())[:110]))
cnt=collections.Counter(o[2] for o in out)
print(cnt)
for o in out:
    if o[2]!='real': print(f"{o[2]:8} {o[0]}  [{o[1]}]  {o[5]}")
print("\n--- ignoring their arguments ---")
for (key,orig,kind,st,ln,body),(k2,o2) in zip(out,rows):
    if kind!='real': continue
    desc=key[key.index('('):key.index(')')+1]
    if desc=='()': continue
    first=orig.split('+')[0]; f,l=first.split(':'); L=lines(f); text='\n'.join(L[int(l)-1:int(l)+400])
    m=re.search(r'\[[^\]]*\]\s*\(([^)]*)\)\s*(->\s*[\w:]+\s*)?\{',text)
    ps=[p.strip().split()[-1].lstrip('&*') if len(p.strip().split())>1 else '' for p in m.group(1).split(',')]
    argp=ps[2] if len(ps)>2 else ''
    if not argp or not re.search(r'\b'+re.escape(argp)+r'\b', body if len(body)<100000 else ''):
        # recompute full body
        print(f"{key}  [{orig}]  {body[:90]}")
