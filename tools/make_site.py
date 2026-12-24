"""Assemble the HTTPS installer. Only publish validated merged ESP32-S3 images."""
import argparse, base64, hashlib, io, json, re, shutil, struct, tarfile, urllib.request
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
MODES = ("native", "uart0", "t-qt-pro-n4r2")
WEB_TOOLS = "https://registry.npmjs.org/esp-web-tools/-/esp-web-tools-10.5.2.tgz"
WEB_SHA512 = "i5qsHv1bnrb/9gmKEN7qIaDTMOMy6OctrgFVXStrU2s79erY2Z7IKydveNk0eDhQTarfwyR4eXspOUIF6kYawg=="

def validate_factory(data):
    def image(off):
        return len(data) >= off+24 and data[off] == 0xE9 and data[off+12:off+14] == b"\x09\x00"
    if not image(0) or not 0x10000 < len(data) <= 4*1024*1024:
        raise ValueError("Not a merged 4-MiB-target ESP32-S3 factory image")
    for p in range(0x8000,0x9000,32):
        magic,typ,sub,offset,size=struct.unpack_from("<HBBII",data,p)
        if magic != 0x50AA: break
        if typ == 0 and sub in (0,0x10):
            if image(offset) and offset+size <= 4*1024*1024 and len(data) <= offset+size:
                return
    raise ValueError("No matching app partition and S3 app image")

def vendor(out, archive=None):
    raw=Path(archive).read_bytes() if archive else urllib.request.urlopen(WEB_TOOLS,timeout=45).read()
    if base64.b64encode(hashlib.sha512(raw).digest()).decode() != WEB_SHA512:
        raise ValueError("esp-web-tools distribution failed pinned SHA-512 verification")
    out.mkdir()
    with tarfile.open(fileobj=io.BytesIO(raw),mode="r:gz") as t:
        for m in t:
            if not m.isfile(): continue
            if m.name=="package/LICENSE": fn="LICENSE"
            elif re.fullmatch(r"package/dist/web/[A-Za-z0-9._-]+",m.name): fn=m.name.split("/")[-1]
            else: continue
            (out/fn).write_bytes(t.extractfile(m).read())
    if not (out/"install-button.js").is_file(): raise ValueError("Installer module missing")

def build(images, out, version, revision, archive=None):
    if not re.fullmatch(r"\d+(?:\.\d+){2}",version): raise ValueError("Expected numeric build version")
    out.mkdir(parents=True,exist_ok=False)
    shutil.copyfile(ROOT/"site/install.html", out/"index.html")
    vendor(out/"vendor",archive)
    client = out/"uart-console"
    shutil.copyfile(ROOT/"tools/uart-console", client)
    sums=[f"{hashlib.sha256(client.read_bytes()).hexdigest()}  uart-console"]
    for mode in MODES:
        data=(images/(mode+".bin")).read_bytes();validate_factory(data)
        folder=out/mode;folder.mkdir()
        (folder/"firmware.factory.bin").write_bytes(data)
        sha=hashlib.sha256(data).hexdigest();sums.append(f"{sha}  {mode}/firmware.factory.bin")
        manifest={"name":"zalatnaicsongor.uart-console","version":version,"new_install_prompt_erase":True,
                  "new_install_improv_wait_time":30,"builds":[{"chipFamily":"ESP32-S3","parts":[{"path":"firmware.factory.bin","offset":0}]}]}
        (folder/"manifest.json").write_text(json.dumps(manifest,indent=2)+"\n")
    (out/"SHA256SUMS").write_text("\n".join(sums)+"\n")
    (out/"build.json").write_text(json.dumps(dict(version=version,commit=revision,esphome="2026.12.2",esp_idf="6.1.1",installer="10.5.2"),indent=2)+"\n")

if __name__=="__main__":
    p=argparse.ArgumentParser()
    p.add_argument("images",type=Path);p.add_argument("output",type=Path)
    p.add_argument("--version",required=True);p.add_argument("--commit",required=True)
    p.add_argument("--vendor-archive",type=Path)
    a=p.parse_args();build(a.images,a.output,a.version,a.commit,a.vendor_archive)
