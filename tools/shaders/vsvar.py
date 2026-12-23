"""Step 5.3 (PC test aid): what makes the vertex shader, blend and raster vary for the same material (Prime 1 runs in
extract/shaders/modes, see moderuns.sh); estimates the generated list size with and without lights as uniforms."""
import sys,collections,glob,os,struct
sys.path.insert(0,'C:/phr/tools/shaders'); import modemap as mm
def hdr(b):
    flags,nt=struct.unpack_from('>II',b,0); p=8+4*nt
    vtx,grp=struct.unpack_from('>II',b,p); return flags,vtx
fields=['components','texgens','lighting','light count','raster','blend']
var={f:collections.Counter() for f in fields}; keys=collections.defaultdict(lambda: collections.defaultdict(set))
lc=collections.Counter(); per_key_vs=collections.defaultdict(set)
for p in glob.glob(mm.MODES+'/*_cpu.txt'):
    name=os.path.basename(p)[:-8]; cpu={}
    for l in open(p):
        f=l.split(); cpu[int(f[2])]=(f[15],f[16])
    vis=name.split('_')[1] if '_' in name and name.split('_')[1] in('thermal','xray','scan') else 'combat'
    for l in open(f'{mm.MODES}/{name}_gpu.txt'):
        a,b=l.split(' | '); f=a.split(); i=int(f[0])
        if i not in cpu: continue
        o=tuple(tuple(int(x,16) if j<2 else int(x) for j,x in enumerate(s.split(','))) for s in f[2:])
        ms=mm.disc_signature(cpu[i][1])
        if not ms or mm.relation(ms,o)[0]=='other': continue
        g=b.split()
        vsf=g[7].split(','); lit=g[9].split(','); raster=g[11]
        mask=int(lit[5],16); en=int(lit[1],16)
        nl=bin(mask & 0xff).count('1') if en else 0
        lc[nl]+=1
        fl,vtx=hdr(bytes.fromhex(cpu[i][1])); r4=bytes.fromhex(cpu[i][0])
        key=(vis,cpu[i][1][:256],r4[0],r4[2:4].hex(),len(o))
        d=keys[key]
        d['components'].add(vsf[0]); d['texgens'].add(tuple(vsf[1:])); d['lighting'].add(tuple(lit[:5])+(en,))
        d['light count'].add(nl); d['raster'].add(raster); d['blend'].add(g[1])
        per_key_vs[key].add((vsf[0],tuple(vsf[1:]),tuple(lit[:5]),nl))
print('per material+model key:',len(keys))
for fld in fields:
    n=sum(1 for d in keys.values() if len(d[fld])>1)
    print(f'  {fld:12s} varies in {n} keys')
print('light counts (draw pairs):',sorted(lc.items()))
rest=sum(1 for k,v in per_key_vs.items() if len({(c,t,l) for c,t,l,n in v})>1)
print('keys whose vertex shader varies in something other than the light count:',rest)
allit=collections.Counter()
for p in glob.glob(mm.MODES+'/*_gpu.txt'):
    for l in open(p):
        g=l.split(" | ")[1].split()
        if len(g)>9: allit[g[9]]+=1
print('distinct lighting setups in all draws:',len(allit))
for k,c in allit.most_common(25): print(' ',c,k)
# per key: lit vs unlit and material source
kind=collections.Counter(); 
for k,d in keys.items():
    en={l[5]!=0 and l[1]!='0' for l in d['lighting']}; src={l[0] for l in d['lighting']}
    kind[('lit' if en=={True} else 'unlit' if en=={False} else 'both', 'src fixed' if len(src)==1 else 'src varies')]+=1
print(kind)
# pipelines: observed vs a cross-product estimate
obs=set(); 
for k,d in keys.items(): pass
obs=set(); gen=set(); setups=collections.defaultdict(set)
for p in glob.glob(mm.MODES+'/*_gpu.txt'):
    for l in open(p):
        g=l.split(' | ')[1].split()
        if len(g)>9: setups[g[9].split(',')[0]].add(g[9])
mat=collections.defaultdict(lambda: collections.defaultdict(set))
for p in glob.glob(mm.MODES+'/*_cpu.txt'):
    name=os.path.basename(p)[:-8]; cpu={}
    for l in open(p):
        f=l.split(); cpu[int(f[2])]=(f[15],f[16])
    for l in open(f'{mm.MODES}/{name}_gpu.txt'):
        a,b=l.split(' | '); f=a.split(); i=int(f[0])
        if i not in cpu: continue
        o=tuple(f[2:]); ms=mm.disc_signature(cpu[i][1])
        if not ms or mm.relation(ms,tuple(tuple(int(x,16) if j<2 else int(x) for j,x in enumerate(s.split(','))) for s in o))[0]=='other': continue
        g=b.split(); obs.add((o,g[1],g[3],g[7],g[9],g[11]))
        m=mat[(cpu[i][1][:256],bytes.fromhex(cpu[i][0])[0])]
        m['ps'].add(o); m['blend'].add(g[1]); m['depth'].add(g[3]); m['vsf'].add(g[7]); m['src'].add(g[9].split(',')[0]); m['raster'].add(g[11])
for m in mat.values():
    for ps in m['ps']:
        for bl in m['blend']:
            for dp in m['depth']:
                for v in m['vsf']:
                    for s in m['src']:
                        for lit in setups[s]:
                            for r in m['raster']: gen.add((ps,bl,dp,v,lit,r))
print('lighting setups per colour source:',{k:len(v) for k,v in setups.items()})
print(f'material-made pipelines drawn: {len(obs)}; material x all lighting setups: {len(gen)} ({len(gen)/len(obs):.1f}x); covered {len(obs & gen)}')
# if the vertex shader took its lights from uniforms (light setup not in the UID): lighting reduces to the colour source
obs2={(o,bl,dp,v,lit.split(',')[0],r) for (o,bl,dp,v,lit,r) in obs}
gen2={(o,bl,dp,v,lit.split(',')[0],r) for (o,bl,dp,v,lit,r) in gen}
print(f'with lights as uniforms: drawn {len(obs2)}, generated {len(gen2)} ({len(gen2)/len(obs2):.2f}x)')
