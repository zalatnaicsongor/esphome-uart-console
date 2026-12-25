import json,tempfile,unittest
from pathlib import Path
from drain import download

class ArchiveReplay(unittest.TestCase):
    def test_disconnect_resume_and_gap(self):
        blob=bytes(range(256))*4500;state={'ID':'a'*32,'Oldest':0,'Next':len(blob),'Missed':0,'Fault':''};fail=True
        def fetch(host,op,*args):
            if op=='status':return json.dumps({'Archive':state}).encode()
            id,i,n=args
            if i>=1<<20 and fail:raise RuntimeError('simulated dropped SSH')
            return blob[i:i+n]
        with tempfile.TemporaryDirectory() as d:
            out=Path(d)/'data'
            with self.assertRaisesRegex(RuntimeError,'SSH'):download('x',out,False,False,fetch)
            self.assertEqual(len(out.read_bytes()),1<<20)
            with out.open('ab') as f:f.write(b'uncommitted')
            fail=False
            download('x',out,False,False,fetch);self.assertEqual(out.read_bytes(),blob)
            state['Oldest']=len(blob)+1;state['Next']=state['Oldest']+2
            with self.assertRaisesRegex(RuntimeError,'gap'):download('x',out,False,False,fetch)
            self.assertEqual(out.read_bytes(),blob)
    def test_restart_rejected(self):
        blob=b"initial"
        state={'ID':'a'*32,'Oldest':0,'Next':len(blob)}
        def fetch(host,op,*args):
            if op=='status':return json.dumps({'Archive':state}).encode()
            id,i,n=args
            return blob[i:i+n]
        with tempfile.TemporaryDirectory() as d:
            out=Path(d)/'data'
            download('x',out,False,False,fetch)
            state.update(ID='b'*32,Oldest=0,Next=0)
            with self.assertRaisesRegex(RuntimeError,'Service restarted'):
                download('x',out,False,False,fetch)
            self.assertEqual(out.read_bytes(),blob)
if __name__=='__main__':unittest.main()
