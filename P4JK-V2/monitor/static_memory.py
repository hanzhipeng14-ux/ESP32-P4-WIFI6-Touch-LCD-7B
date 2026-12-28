"""Read local ESP32-P4 ELF32 and matching GNU ld map without third-party packages."""
from collections import Counter
from pathlib import Path
import hashlib
import re
import struct

ROOT = Path(__file__).resolve().parents[1]


def section_data(f):
    head = f.read(52)
    if head[:6] != b"\x7fELF\x01\x01" or len(head)!=52:
        raise ValueError("ELF 格式错误")
    f.seek(struct.unpack_from("<I",head,32)[0])
    size,count,idx = struct.unpack_from("<HHH",head,46)
    if size!=40 or idx>=count:
        raise ValueError("ELF 节表错误")
    sections = [struct.unpack("<10I",f.read(size)) for _ in range(count)]

    def content(s):
        f.seek(s[4])
        return f.read(s[5])

    def string(table,off):
        return table[off:table.index(b"\0",off)].decode("utf8","replace")

    names = content(sections[idx])
    regions, objects = {}, []
    for i,s in enumerate(sections):
        if s[2]&2 and s[5]:
            name = string(names,s[0])
            if "dummy" in name:
                continue
            kind = ("RAM" if name.startswith((".dram",".iram")) else
                    "PSRAM" if name.startswith(".ext_ram") else
                    "Flash" if name.startswith(".flash") or name==".eh_frame" else "其他")
            regions[i] = name,s[3],s[5],kind
    for s in sections:
        if s[1]!=2:
            continue
        strings = content(sections[s[6]])
        for off,addr,n,info,_,idx in struct.iter_unpack("<IIIBBH",content(s)):
            if idx in regions and n and info&15 == 1:
                objects.append((string(strings,off),regions[idx][0],n))
    return regions, sorted(objects,key=lambda x:-x[2])


def modules(path, regions):
    totals = Counter()
    expected = {(name,a,n) for name,a,n,_ in regions.values()
                if name in (".dram0.bss",".dram0.data",".flash.text",".iram0.text")}
    if not expected:
        raise ValueError("未知布局")
    entry = re.compile(r"^\s+(?:\.\S+\s+)?0x(\w+)\s+0x(\w+)\s+(\S+\.a)\(([^)]+)\)")
    header = re.compile(r"^(\.\S+)\s+0x(\w+)\s+0x(\w+)")
    with path.open(encoding="utf8",errors="replace") as f:
        for line in f:
            if line.startswith("Linker script and memory map"):
                break
        last = {}
        for line in f:
            h = header.match(line)
            if h:
                expected.discard((h[1],int(h[2],16),int(h[3],16)))
            m = entry.match(line)
            if not m:
                continue
            addr, n = int(m[1],16),int(m[2],16)
            if not n:
                continue
            for name,a,length,kind in regions.values():
                if a<=addr and addr+n<=a+length and addr>=last.get(name,0):
                    last[name] = addr+n
                    totals[Path(m[3]).name,m[4],kind] += n
                    totals["未归属及对齐","",kind] -= n
                    break
    if expected:
        raise ValueError("MAP 与 ELF 布局不匹配")
    for _,_,n,kind in regions.values():
        totals["未归属及对齐","",kind] += n
    return totals


def analyze(image, root=ROOT):
    cache = root/".cache/build/p4jk_v2.elf"
    for path in [cache,*sorted((root/"output").glob("*/p4jk_v2.elf"),reverse=True)]:
        if not path.is_file():
            continue
        with path.open("rb") as f:
            if hashlib.file_digest(f,"sha256").hexdigest()[:16]!=image:
                continue
            f.seek(0)
            regions, objects = section_data(f)
        try:
            totals = modules(path.with_suffix(".map"),regions)
            msg = "MAP 按节地址与大小核对，归属为估算"
        except (OSError,ValueError):
            totals = {}
            msg = "无匹配 MAP，仅显示 ELF"
        return msg,regions,objects,totals
    raise ValueError("未找到匹配 ELF，已跳过静态分析")
