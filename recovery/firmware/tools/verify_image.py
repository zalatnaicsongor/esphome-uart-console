"""Verify merged image vs IDF's linked artifacts and inspect USB descriptors in ELF."""
import argparse, json, struct
from pathlib import Path
from elftools.elf.elffile import ELFFile
p=argparse.ArgumentParser()
p.add_argument('build',type=Path);p.add_argument('factory',type=Path); a=p.parse_args()
desc=json.loads((a.build/'project_description.json').read_text())
assert desc['target']=='esp32s3' and desc['git_revision']=='v6.1.1', desc['git_revision']
print(f"Target {desc['target']} / SDK {desc['git_revision']} / app {desc['project_version']}")
factory=a.factory.read_bytes()
for offset, rel in [(0,'bootloader/bootloader.bin'),(0x8000,'partition_table/partition-table.bin'),(0x10000,'recovery_uart.bin')]:
    image=(a.build/rel).read_bytes()
    assert factory[offset:offset+len(image)]==image,(rel,offset)
    print(f"PASS factory @ {offset:#08x}: {rel} ({len(image)} bytes)")
with open(a.build/'recovery_uart.elf','rb') as f:
    e=ELFFile(f); sy=e.get_section_by_name('.symtab')
    def data(name):
        s=sy.get_symbol_by_name(name)[0];sec=e.get_section(s['st_shndx'])
        start=s['st_value']-sec['sh_addr']
        return sec.data()[start:start+s['st_size']]
    dev=data('descriptor_dev_default')
    assert struct.unpack_from('<HH', dev,8)==(0x303a,0x4002)
    cfg=data('descriptor_fs_cfg_default')
    assert cfg[4]==4
    i=0; ifaces=[]
    while i<len(cfg):
        size,kind=cfg[i:i+2];assert size>=2
        if kind==4:ifaces.append((cfg[i+2],cfg[i+5]))
        i+=size
    assert ifaces==[(0,2),(1,10),(2,2),(3,10)]
    print("PASS executable USB descriptors: VID_303A PID_4002; MI_00+01 data; MI_02+03 diagnostics")
