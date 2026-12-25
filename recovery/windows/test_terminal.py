import os,pathlib,pty,select,subprocess,sys,tempfile,termios,time,unittest
class TerminalSmoke(unittest.TestCase):
    def test_stdio_pty(self):
        with tempfile.TemporaryDirectory() as d:
            stub=pathlib.Path(d)/'ssh'
            stub.write_text('#!/usr/bin/env python3\nimport os\nos.write(1,b"READY")\nwhile True:\n b=os.read(0,4096)\n if not b:break\n os.write(1,b)\n');stub.chmod(0o700)
            m,s=pty.openpty();baseline=termios.tcgetattr(s)
            proc=subprocess.Popen([sys.executable,'terminal.py','mock'],stdin=s,stdout=s,stderr=s,env={**os.environ,'PATH':d+os.pathsep+os.environ['PATH']})
            def receive(want):
                data=b'';deadline=time.monotonic()+3
                while len(data)<len(want):
                    if not select.select([m],[],[],max(0,deadline-time.monotonic()))[0]:self.fail(repr(data))
                    data+=os.read(m,4096)
                self.assertEqual(data,want)
            try:
                receive(b'READY'); payload=b'\x1b[34m\x00\x03\r\n\xff';os.write(m,payload);receive(payload);os.write(m,b'\x1d')
                self.assertEqual(proc.wait(timeout=3),0);self.assertEqual(termios.tcgetattr(s),baseline)
            finally:
                if proc.poll() is None:proc.kill();proc.wait()
                os.close(m);os.close(s)
if __name__=='__main__':unittest.main()
