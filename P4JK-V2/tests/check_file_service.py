"""Run after simulator/verify.ps1. Use an isolated loopback server and empty disk."""
import datetime
import http.client
import os
from pathlib import Path
import subprocess
import time
import traceback
from urllib.parse import quote

base = Path(__file__).resolve().parents[1] / "output"
out = base / datetime.datetime.now().strftime("files-%Y%m%d-%H%M%S-%f")
origin = "http://127.0.0.1:8080"
print(out, flush=True)


def request(action, path="", data=b"", expected=200, source=origin, target=None):
    url = "/tf/" + action + "?" + quote(path, safe="")
    if target is not None:
        url += "&" + quote(target, safe="")
    method = "GET" if action in ("get", "list", "exists") else "POST"
    conn = http.client.HTTPConnection("127.0.0.1", 8080, timeout=8)
    try:
        conn.request(method, url, data, {"Origin": source, "X-TF-Request": "1"})
        result = conn.getresponse()
        body = result.read()
        if result.status != expected:
            raise RuntimeError((action, result.status, body[:160]))
        return body
    finally:
        conn.close()


def verify(log):
    name = "测试目录"
    file = name + "/中文 +&.bin"
    data = os.urandom(132017)
    request("mkdir", "../bad", expected=400)
    request("mkdir", name, expected=403, source="http://example.invalid")
    request("mkdir", name)
    assert name in request("list").decode()
    assert request("exists", file) == b"new"
    request("upload", file, data)
    assert request("get", file) == data
    assert request("exists", file) == b"exists"
    request("upload", file, expected=409)
    request("delete", name, expected=409)
    conn = http.client.HTTPConnection("127.0.0.1", 8080, timeout=8)
    conn.request("POST", "/tf/replace?" + quote(file), b"partial",
                 {"Origin": origin, "X-TF-Request": "1", "Content-Length": "50000"})
    conn.close()
    assert request("get", file) == data
    assert not list((out / "sim-tf").rglob(".p4-*.tmp"))
    request("replace", file, b"123")
    request("rename", file, target=name + "/新名")
    assert request("get", name + "/新名") == b"123"
    print("PASS loopback transfer and rollback", file=log, flush=True)
    edge = Path(os.environ["ProgramFiles(x86)"]) / "Microsoft/Edge/Application/msedge.exe"
    result = subprocess.run([edge, "--headless", "--no-first-run", "--no-default-browser-check",
                             "--disable-background-networking", "--disable-sync", "--disable-extensions",
                             "--user-data-dir=" + str(out / "profile"), "--virtual-time-budget=5000",
                             "--dump-dom", origin + "/tf"], stdout=subprocess.PIPE, stderr=log,
                            timeout=35, check=True)
    (out / "page.html").write_bytes(result.stdout)
    assert name.encode() in result.stdout
    print("PASS browser directory", file=log, flush=True)
    request("delete", name + "/新名")
    request("delete", name)
    assert not any((out / "sim-tf").iterdir())


def run(log):
    with (out / "server.log").open("wb") as server:
        p = subprocess.Popen([base / "simulator/P4Simulator.exe", "--serve-test"],
                             cwd=out, stdin=subprocess.PIPE, stdout=server, stderr=subprocess.STDOUT)
        try:
            for _ in range(100):
                if p.poll() is not None:
                    raise RuntimeError("Simulator exited; see server.log")
                if b"READY 127.0.0.1" in (out / "server.log").read_bytes():
                    break
                time.sleep(.1)
            else:
                raise TimeoutError("Server startup")
            verify(log)
        finally:
            try:
                p.communicate(b"\n", timeout=12)
            except subprocess.TimeoutExpired:
                p.kill()
                p.wait()
                raise
        assert p.returncode == 0


if __name__ == "__main__":
    out.mkdir()
    with (out / "progress.log").open("w", encoding="utf8") as log:
        try:
            if not __debug__:
                raise RuntimeError("Tests require Python assertions")
            run(log)
            print("PASS shutdown", file=log, flush=True)
        except BaseException:
            traceback.print_exc(file=log)
            log.flush()
            (out / "任务失败").touch()
            raise
        (out / "任务已完成").touch()
