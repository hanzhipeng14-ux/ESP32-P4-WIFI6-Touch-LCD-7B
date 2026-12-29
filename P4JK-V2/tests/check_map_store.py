"""Reference VPK1 format fixtures. No device, TF writes, or firmware execution."""
import struct
import unittest
from zlib import crc32

BANK = 20480
DATA = 2 * BANK
HEAD = struct.Struct("<7I")
ENTRY = struct.Struct("<4I")
MAGIC = 0x314B5056


def address(layer, z, x, y):
    if not (0 <= layer < 6 and 3 <= z <= 18 and 0 <= x < 2**z and 0 <= y < 2**z):
        raise ValueError("key")
    return (MAGIC, layer, z, x//32, y//32), (y%32)*32 + x%32


def image(key, gen, offset, payload):
    head, slot = address(*key)
    bank = bytearray(BANK)
    HEAD.pack_into(bank, 0, *head, gen, offset+len(payload))
    ENTRY.pack_into(bank, 4092 + slot*16, offset, len(payload), 0, crc32(payload))
    struct.pack_into("<I", bank, BANK-4, crc32(bank[:-4]))
    return bank


def read(data, key):
    head, slot = address(*key)
    choices = []
    for start in (0, BANK):
        block = data[start:start+BANK]
        if len(block)!=BANK or crc32(block[:-4])!=struct.unpack_from("<I",block,BANK-4)[0]:
            continue
        info = HEAD.unpack_from(block)
        if info[:5]==head and info[5] and DATA<=info[6]<=min(len(data),0x7fff0000):
            choices.append((info[5],info[6],block))
    if not choices:
        return None
    _, end, block = max(choices,key=lambda r:r[0])
    pos, size, _, checksum = ENTRY.unpack_from(block,4092+slot*16)
    if not (0<size<=320*1024 and DATA<=pos<=end-size):
        return None
    raw = data[pos:pos+size]
    return raw if crc32(raw)==checksum else None


class Packs(unittest.TestCase):
    def test_grid_and_layers(self):
        self.assertEqual(len({address(0,10,x,y)[1] for x in range(32) for y in range(32)}),1024)
        for layer in range(6):
            key=(layer,10,31,31)
            data=image(key,1,DATA,b"a")+bytes(BANK)+b"a"
            self.assertEqual(read(data,key),b"a")
            for wrong in [((layer+1)%6,10,31,31),(layer,10,63,31),(layer,10,30,31),(layer,11,31,31)]:
                self.assertIsNone(read(data,wrong))
        with self.assertRaises(ValueError):
            address(1,10,1024,0)

    def test_interrupted_update(self):
        key=(1,13,32,32)
        old=image(key,1,DATA,b"old")
        new=image(key,2,DATA+3,b"new")
        for length in (0,1,4096,8192,BANK-4):
            torn=new[:length]+bytes(BANK-length)
            self.assertEqual(read(old+torn+b"oldnew",key),b"old")
        self.assertEqual(read(old+new+b"oldn",key),b"old")
        self.assertEqual(read(old+new+b"oldnew",key),b"new")
        self.assertIsNone(read(old+new+b"oldbad",key))

    def test_invalid_record(self):
        key=(0,10,1,1)
        for pos,size in [(0,1),(DATA,0),(DATA+1,1),(DATA,320*1024+1),(0xffffffff,4)]:
            b=image(key,1,DATA,b"a")
            ENTRY.pack_into(b,4092+33*16,pos,size,0,crc32(b"a"))
            struct.pack_into("<I",b,BANK-4,crc32(b[:-4]))
            self.assertIsNone(read(b+bytes(BANK)+b"a",key))


if __name__=="__main__":
    unittest.main()
