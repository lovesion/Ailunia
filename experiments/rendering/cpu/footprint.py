# Guest-only sampler. Own non-interactive test processes and their children.
import os,sys,csv,time
from pathlib import Path
import collections
def info(pid):
    p=Path('/proc')/str(pid)
    assert p.stat().st_uid==os.getuid()
    fields=(p/'stat').read_text().rsplit(')',1)[1].split()
    return int(fields[19]),int(fields[1]),int(fields[11])+int(fields[12])
def children(p):
    seen=set()
    for thread in (p/'task').iterdir():
        try:
            for pid in (thread/'children').read_text().split():
                seen.add(int(pid))
        except FileNotFoundError:pass
    return seen
names=['Pss','Rss','Pss_Anon','Pss_File','Pss_Shmem','SwapPss','AnonHugePages']
def read(pid):
    p=Path('/proc')/str(pid)
    m={l.split(':')[0]:int(l.split()[1])for l in (p/'smaps_rollup').read_text().splitlines()[1:]}
    return [len(list((p/'task').iterdir())),*[m[k]for k in names]]
def family(root,start):
    assert info(root)[0]==start
    p=Path('/proc')/str(root)
    main=read(root)
    pending=[(x,root)for x in children(p)]
    seen={root}
    count=skipped=0
    stats=[0,0,0]
    while pending:
        child,parent=pending.pop()
        if child in seen:continue
        seen.add(child)
        try:
            t0,ppid,_=info(child)
            if ppid!=parent:
                skipped+=1;continue
            row=read(child)
            more=children(Path('/proc')/str(child))
            if info(child)[:2]!=(t0,ppid):
                skipped+=1;continue
            count+=1
            for k in range(3):stats[k]+=row[k]
            pending.extend((x,child) for x in more)
        except (OSError,AssertionError,KeyError,IndexError):skipped+=1
    t1,_,ticks=info(root)
    assert t1==start
    return [*main,ticks,count,*stats,skipped]
def init(pid):
    p=Path('/proc')/str(pid)
    assert (p/'comm').read_text().strip() in ('ailunia','calico-shell','noctalia')
    comp=[]
    for x in Path('/proc').iterdir():
        try:
            if x.name.isdigit() and x.stat().st_uid==os.getuid() and (x/'comm').read_text().strip()=='umbriel' and 'State:\tZ' not in (x/'status').read_text():
                comp.append(int(x.name))
        except FileNotFoundError:pass
    assert len(comp)==1,comp
    return pid,info(pid)[0],comp[0],info(comp[0])[0]
header=['window','ms','threads',*[k+'_KiB'for k in names],'cpu_ticks','children','child_threads','child_Pss_KiB','child_Rss_KiB','missed_children','umbriel_threads','umbriel_Pss_KiB','umbriel_Rss_KiB','umbriel_ticks']
def capture(state,name,duration,writer):
    pid,ident,cmp,cid=state
    start=time.monotonic()
    for k in range(duration+1):
        time.sleep(max(0,start+k-time.monotonic()))
        t=round((time.monotonic()-start)*1000)
        root=family(pid,ident)
        cmpdata=read(cmp)
        ci,_,cticks=info(cmp)
        assert ci==cid
        writer.writerow([name,t,*root,*cmpdata[:3],cticks])
if __name__=='__main__':
    pid,out,window,duration=sys.argv[1:]
    with Path(out).open('w')as f:
        wr=csv.writer(f,lineterminator='\n');wr.writerow(header)
        capture(init(int(pid)),window,int(duration),wr)
