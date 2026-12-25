#!/usr/bin/env python3
"""Unix/macOS raw SSH terminal. Ctrl-] exits locally without touching the UART."""
import argparse, os, re, select, signal, subprocess, sys, termios, tty

def writeall(fd,b):
    while b:b=b[os.write(fd,b):]
def run(host,mode):
    if not sys.stdin.isatty() or not sys.stdout.isatty():raise SystemExit('Use a real terminal; for automation use ssh -T directly.')
    child=subprocess.Popen(['ssh','-T','-e','none','-o','BatchMode=yes','--',host,mode],stdin=subprocess.PIPE,stdout=subprocess.PIPE,bufsize=0)
    old=termios.tcgetattr(0)
    def stop(*_):raise KeyboardInterrupt
    original={s:signal.signal(s,stop) for s in (signal.SIGHUP,signal.SIGTERM)}
    try:
        tty.setraw(0)
        while True:
            ready,_,_=select.select([0,child.stdout],[],[])
            if child.stdout in ready:
                b=os.read(child.stdout.fileno(),16384)
                if not b:break
                writeall(1,b)
            if 0 in ready:
                b=os.read(0,4096)
                if not b:break
                before,escape,_=b.partition(b'\x1d')
                if before:writeall(child.stdin.fileno(),before)
                if escape:break
    except (KeyboardInterrupt,BrokenPipeError):pass
    finally:
        termios.tcsetattr(0,termios.TCSADRAIN,old)
        for s,handler in original.items():signal.signal(s,handler)
        child.stdin.close()
        if child.poll() is None:child.terminate()
        try:child.wait(timeout=3)
        except subprocess.TimeoutExpired:child.kill();child.wait()
if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('ssh_alias')
    a=p.parse_args()
    if not re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9_.@:-]*',a.ssh_alias):p.error('invalid SSH alias')
    run(a.ssh_alias,'attach')
