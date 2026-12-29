"""Incremental V2 build and application-only update for the factory layout."""
from contextlib import contextmanager, redirect_stdout, redirect_stderr
from datetime import datetime
from pathlib import Path
import hashlib
import msvcrt
import subprocess
import sys
import time
import traceback

import esptool

ROOT = Path(__file__).resolve().parents[1]
PORT = "COM6"
APP = 0x100000
APP_SIZE = 10 * 1024 * 1024
TABLE_SHA256 = "54a45b004c6894076e5086898eeb676727a5bb7aedfee476a042a8ff604388f4"


class Tee:
    def __init__(self, log):
        self.log = log

    def write(self, text):
        sys.__stdout__.write(text)
        return self.log.write(text)

    def flush(self):
        sys.__stdout__.flush()
        self.log.flush()


def validate(folder):
    if not (folder / "任务已完成").is_file() or (folder / "任务失败").exists():
        raise RuntimeError("Build did not finish successfully")
    table = (folder / "partition-table.bin").read_bytes()
    # Only accept the verified 10 MiB factory layout. OTA layouts need a different updater.
    if hashlib.sha256(table).hexdigest() != TABLE_SHA256:
        raise RuntimeError("Expected the 10 MiB factory layout. Rebuild before flashing.")
    data = (folder / "p4jk_v2.bin").read_bytes()
    if not 288 <= len(data) <= APP_SIZE or data[:1] != b"\xe9" or data[12:14] != b"\x12\x00":
        raise RuntimeError("Invalid ESP32-P4 image or size")
    if data[80:112].split(b"\0")[0] != b"p4jk_v2" or data[23] != 1 or hashlib.sha256(data[:-32]).digest() != data[-32:]:
        raise RuntimeError("Invalid project name or image digest")
    print(f"Validated application: {len(data)} bytes")
    return table, data


def device_id(rom):
    if rom.CHIP_NAME != "ESP32-P4":
        raise RuntimeError(f"Unexpected chip on {PORT}: {rom.CHIP_NAME}")
    return rom.read_mac()


@contextmanager
def timed(stage):
    start = time.monotonic()
    try:
        yield
    finally:
        print(f"{stage}耗时 {time.monotonic() - start:.2f} 秒")


def run(stamp):
    print(f"Checking ESP32-P4 on {PORT}")
    with esptool.detect_chip(PORT) as rom:
        mac = device_id(rom)
        esptool.reset_chip(rom)
    folder = ROOT / "output" / ("编译-" + stamp)
    print(f"Build stage: {folder}")
    with timed("编译"), subprocess.Popen(["python", "-B", "-u", "tools/build_v2.py", stamp],
                          cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          encoding="utf-8", errors="replace") as proc:
        for line in proc.stdout:
            print(line, end="")
        if proc.wait():
            raise RuntimeError("Build failed. No flash attempted.")
    table, data = validate(folder)
    with esptool.detect_chip(PORT) as rom:
        if device_id(rom) != mac:
            raise RuntimeError("Device changed during build")
        esp = rom.run_stub()
        esp.change_baud(460800)
        esptool.attach_flash(esp)
        if esptool.read_flash(esp, 0x8000, len(table)) != table:
            raise RuntimeError("Device partition table differs from the 10 MiB layout. Flash cancelled. Separate partition migration required.")
        images = [(APP, data)]
        print("Writing factory application only at 0x100000")
        with timed("刷写"):
            esptool.write_flash(esp, images)
        with timed("写后校验"):
            esptool.verify_flash(esp, images)
        esptool.reset_chip(esp)


def main():
    stamp = datetime.now().strftime("%Y%m%d-%H%M%S-%f")
    out = ROOT / "output" / ("编译刷写-" + stamp)
    out.mkdir(parents=True, exist_ok=False)
    start = time.monotonic()
    with (out / "progress.log").open("x", encoding="utf-8", buffering=1) as log:
        stream = Tee(log)
        with redirect_stdout(stream), redirect_stderr(stream):
            print(f"Build + flash results: {out}")
            try:
                cache = ROOT / ".cache"
                cache.mkdir(exist_ok=True)
                with (cache / "flash-COM6.lock").open("a+b") as lock:
                    lock.seek(0)
                    try:
                        try:
                            msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
                        except PermissionError:
                            # The monitor briefly probes this byte during reads.
                            time.sleep(.05)
                            lock.seek(0)
                            msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
                    except PermissionError:
                        message = f"已有编译刷写任务正在运行（{PORT}）。本次未启动，请查看原窗口。"
                        print(message)
                        (out / "error.txt").write_text(message, encoding="utf-8")
                        (out / "任务失败").touch(exist_ok=False)
                        return 1
                    # Hold byte 0 to request release. Wait until the monitor has
                    # closed COM6 and released byte 1 before probing the device.
                    print(f"Waiting for monitor to release {PORT}")
                    lock.seek(1)
                    msvcrt.locking(lock.fileno(), msvcrt.LK_LOCK, 1)
                    run(stamp)
                print(f"Application verified, reset requested. Total {time.monotonic()-start:.1f}s")
                stream.flush()
                (out / "任务已完成").touch(exist_ok=False)
                return 0
            except (Exception, KeyboardInterrupt):
                details = traceback.format_exc()
                print(details)
                print(f"FAILED after {time.monotonic()-start:.1f}s")
                (out / "error.txt").write_text(details, encoding="utf-8")
                (out / "任务失败").touch(exist_ok=False)
                return 1


if __name__ == "__main__":
    raise SystemExit(main())
