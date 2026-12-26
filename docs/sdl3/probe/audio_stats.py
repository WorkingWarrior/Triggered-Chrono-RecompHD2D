"""Queue statistics from ct_sdl_engine --log-audio stderr. usage: audio_stats.py LOG..."""
import re,sys,statistics as s
for f in sys.argv[1:]:
    q=[];r=[];u=0
    for l in open(f):
        m=re.search(r'frame (\d+) audio queued (\d+) avg \S+ rate x(\S+)',l)
        if m: q.append((int(m[1]),int(m[2])));r.append(float(m[3]));u+='UNDERRUN' in l
    w=[v for n,v in q if n>120]; rr=r[120:]
    x=[n for n,v in q if n>120]; mx=s.mean(x);mw=s.mean(w)
    slope=sum((a-mx)*(b-mw) for a,b in zip(x,w))/sum((a-mx)**2 for a in x)
    w2=sorted(w)
    print(f"{f}: n={len(q)} empty={u} queue(f>120) min={w2[0]} med={s.median(w2):.0f} p95={w2[int(.95*len(w2))]} max={w2[-1]} slope={slope*60.0988:.2f} fr/s rate {min(rr):.4f}..{max(rr):.4f} mean {s.mean(rr):.5f}")
    print('  over drop limit frames:',sum(v>10880 for v in w))
