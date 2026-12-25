#!/usr/bin/env python3
"""Download exact byte ranges via key-authenticated SSH, maintaining a local durable cursor on the operator workstation (not the host)."""
import argparse, json, os, re, subprocess, sys, time
from pathlib import Path
from contextlib import contextmanager

def remote(host, *command):
    return subprocess.run(['ssh','-T','-o','BatchMode=yes','-o','ConnectTimeout=10','--',host,*map(str,command)],stdin=subprocess.DEVNULL,stdout=subprocess.PIPE,check=True).stdout

def save(path, state):
    tmp=path.with_name(path.name+'.tmp')
    with tmp.open('w') as f:
        json.dump(state,f); f.flush(); os.fsync(f.fileno())
    os.replace(tmp,path)
    if os.name=='posix':
        fd=os.open(str(path.parent),os.O_RDONLY)
        try: os.fsync(fd)
        finally: os.close(fd)

@contextmanager
def locked(path):
    # OS advisory locks automatically release on an interrupted download.
    with path.open('a+b') as f:
        if os.name=='nt':
            import msvcrt
            if not f.tell(): f.write(b'0');f.flush()
            f.seek(0); msvcrt.locking(f.fileno(),msvcrt.LK_NBLCK,1)
        else:
            import fcntl
            fcntl.flock(f,fcntl.LOCK_EX|fcntl.LOCK_NB)
        yield

def download(host,out,accept,follow,fetch=remote):
    meta=out.with_name(out.name+'.cursor.json')
    with locked(out.with_name(out.name+'.lock')):
        if meta.exists(): state=json.loads(meta.read_text())
        else:
            if out.exists():raise ValueError('Output exists without its cursor; choose a fresh path.')
            state=None
        while True:
            status=json.loads(fetch(host,'status'));a=status['Archive'];old,end=a['Oldest'],a['Next']
            if not a['ID']:raise RuntimeError('No archive identity')
            if state is None:
                if old and not accept:raise RuntimeError(f'RAM history [0,{old}) already overwritten. Use --from-oldest to explicitly start at {old}.')
                print(f'Starting at retained byte {old}, stream {a["ID"]}.',file=sys.stderr)
                state={'id':a['ID'],'start':old,'next':old}
                with out.open('xb') as f:f.flush();os.fsync(f.fileno())
                save(meta,state)
            if state['id']!=a['ID']:raise RuntimeError('Service restarted (new RAM stream): keep this export; start a new output file.')
            pos=state['next']
            if pos<old:raise RuntimeError(f'RAM capture overrun: gap [{pos},{old}) no longer retained. Existing export was not modified; use a new path and --from-oldest.')
            if pos>end:raise RuntimeError('Server capture moved backwards. Preserve both files and investigate.')
            with out.open('r+b') as f:
                committed=pos-state['start']
                if f.seek(0,2)<committed:raise RuntimeError('Local file shorter than durable cursor; do not append.')
                # Only discard any suffix not committed before a local process/host crash.
                f.truncate(committed);f.seek(committed)
                while pos<end:
                    n=min(1<<20,end-pos);data=fetch(host,'read',a['ID'],pos,n)
                    if len(data)!=n:raise RuntimeError(f'Incomplete transfer at {pos}; cursor unchanged.')
                    f.write(data);f.flush();os.fsync(f.fileno());pos+=n;state['next']=pos;save(meta,state)
            if not follow:
                print(f'Drained through exclusive offset {pos}; rerun the same command to resume.',file=sys.stderr);return
            time.sleep(2)

if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('ssh_alias');p.add_argument('output',type=Path,help='explicit local file to write; run on the operator workstation, not the Windows host');p.add_argument('--follow',action='store_true');p.add_argument('--from-oldest',action='store_true',help='allow starting a NEW export after older data has already rolled off')
    a=p.parse_args()
    if not re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9_.@:-]*',a.ssh_alias):p.error('invalid SSH alias')
    os.umask(0o077)
    try:download(a.ssh_alias,a.output,a.from_oldest,a.follow)
    except (OSError,ValueError,RuntimeError,subprocess.CalledProcessError) as e:sys.exit(str(e))
