"""Read a downloaded P4ROAD1.BIN in chronological order; emit CSV to stdout."""
import csv
import struct
import sys
from pathlib import Path

ROW = struct.Struct("<Q8I4h8B2I")
LIMIT = 512 * 1024
FIELDS = ("boot ms ram_free dma_free psram_free ram_largest dma_largest psram_largest "
          "underruns cpu0_per_mille cpu1_per_mille hz10 kmh10 zoom downloads flags "
          "fix satellites step reset version dropped").split()


def checksum(data):
    value = 2166136261
    for b in data:
        value = ((value ^ b) * 16777619) & 0xffffffff
    return value


def records(data):
    cursor = 0
    if len(data) == LIMIT + 4:
        cursor, = struct.unpack_from("<I", data, LIMIT)
        if cursor >= LIMIT or cursor % ROW.size:
            raise ValueError("行车记录游标损坏")
        data = data[cursor:LIMIT] + data[:cursor]
    if not data or len(data) > LIMIT:
        raise ValueError("行车记录长度无效")
    for offset in range(0, len(data), ROW.size):
        raw = data[offset:offset+ROW.size]
        if len(raw) != ROW.size or raw[55] != 1 or checksum(raw[:60]) != int.from_bytes(raw[60:], "little"):
            print(f"跳过损坏记录 {offset//ROW.size+1}", file=sys.stderr)
            continue
        row = ROW.unpack(raw)
        yield (f"{row[0]:016x}", *row[1:-1])


if __name__ == "__main__":
    writer = csv.writer(sys.stdout, lineterminator="\n")
    writer.writerow(FIELDS)
    with Path(sys.argv[1]).open("rb") as stream:
        rows = list(records(stream.read(LIMIT+5)))
    if not rows:
        sys.exit("无有效行车记录")
    writer.writerows(rows)
