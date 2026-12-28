"""P4JK live transport. Pairing pins a device certificate; credentials use Windows DPAPI."""
import ctypes
import hashlib
import ipaddress
import json
from pathlib import Path
import queue
import re
import secrets
import sqlite3
import ssl
import sys
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / ".cache/monitor-packages"))
from websockets.sync.client import connect
from zeroconf import IPVersion, ServiceBrowser, ServiceListener, Zeroconf

METRICS = ("cpu0", "cpu1", "ram", "dma", "psram", "flash")
TYPE = "_p4jk._tcp.local."


def protect(data, decrypt=False):
    class Blob(ctypes.Structure):
        _fields_ = [("length", ctypes.c_uint32), ("ptr", ctypes.c_void_p)]
    buffer = ctypes.create_string_buffer(data)
    src = Blob(len(data), ctypes.addressof(buffer))
    out = Blob()
    api = ctypes.windll.crypt32
    fn = api.CryptUnprotectData if decrypt else api.CryptProtectData
    if not fn(ctypes.byref(src), None, None, None, None, 1, ctypes.byref(out)):
        raise ctypes.WinError()
    try:
        return ctypes.string_at(out.ptr, out.length)
    finally:
        ctypes.windll.kernel32.LocalFree(ctypes.c_void_p(out.ptr))


def code_for(pin, token):
    digest = hashlib.sha256(bytes.fromhex(pin) + token.encode("ascii")).digest()
    return int.from_bytes(digest[:4], "big") % 900000 + 100000


def check_sample(s):
    if not isinstance(s, dict) or set(s) != set(
        "v type device boot firmware image seq uptime rssi cpu ram dma psram flash cursor".split()
    ) or s["type"] != "sample" or s["v"] != 1:
        raise ValueError("sample")
    for field, length in (("device",12),("boot",16),("image",16)):
        if not isinstance(s[field],str) or not re.fullmatch("[0-9a-f]{%d}" % length, s[field]):
            raise ValueError(field)
    if not re.fullmatch(r"[a-zA-Z0-9_.-]{1,32}", s["firmware"]):
        raise ValueError("firmware")
    for key in ("seq", "cursor", "rssi", "uptime"):
        if type(s[key]) is not int or not (0 if key != "rssi" else -128) <= s[key] < 2**63:
            raise ValueError(key)
    if len(s["cpu"]) != 2 or any(type(i) is not int or not -1 <= i <= 1000 for i in s["cpu"]):
        raise ValueError("cpu")
    for key in METRICS[2:]:
        used, total, extra = s[key]
        if not all(type(i) is int and 0 <= i <= 2**32 for i in (used,total,extra)) or used > total:
            raise ValueError(key)


class Store:
    def __init__(self, history):
        self.history = history
        history.db.execute("PRAGMA journal_mode=WAL")
        self.db = history.db
        self.db.executescript("""
            CREATE INDEX IF NOT EXISTS op_filters ON operations(device,boot,app,module,action);
            CREATE TABLE IF NOT EXISTS monitor_settings(name TEXT PRIMARY KEY,value TEXT);
            CREATE TABLE IF NOT EXISTS peers(pin TEXT PRIMARY KEY, secret BLOB, device TEXT);
            CREATE TABLE IF NOT EXISTS samples(
                device TEXT, boot TEXT, seq INTEGER, image TEXT, firmware TEXT, uptime INTEGER,
                received INTEGER, latency REAL, payload TEXT, PRIMARY KEY(device,boot,seq));
            CREATE INDEX IF NOT EXISTS by_version ON samples(device,image,received);
            CREATE TABLE IF NOT EXISTS receipts(device TEXT, boot TEXT, cursor INTEGER,
                PRIMARY KEY(device,boot));
        """)

    def save(self, sample, events, latency):
        check_sample(sample)
        identity = sample["device"],sample["boot"]
        for event in events:
            if (event["device"],event["boot"],event["firmware"]) != (*identity,sample["firmware"]):
                raise ValueError("mixed session")
        if events and events[-1]["seq"] != sample["cursor"]:
            raise ValueError("cursor")
        if events:
            self.history.ingest(json.dumps(e) for e in events)
        with self.db:
            self.db.execute("INSERT OR IGNORE INTO samples VALUES(?,?,?,?,?,?,?,?,?)",
                            (*identity,sample["seq"],sample["image"],sample["firmware"],sample["uptime"],
                             time.time_ns(),latency,json.dumps(sample)))
            self.db.execute("INSERT INTO receipts VALUES(?,?,?) ON CONFLICT(device,boot) DO UPDATE SET cursor=max(cursor,excluded.cursor)", (*identity,sample["cursor"]))

    def last_peer(self):
        pin = self.db.execute("SELECT value FROM monitor_settings WHERE name='last_pin'").fetchone()
        if pin:
            return self.db.execute("SELECT pin,device FROM peers WHERE pin=?", (pin[0],)).fetchone()
        # Older versions saved only the address. Avoid guessing between peers.
        peers = self.db.execute("SELECT pin,device FROM peers LIMIT 2").fetchall()
        return peers[0] if len(peers) == 1 else None

    def cursor(self, device, boot):
        row = self.db.execute("SELECT cursor FROM receipts WHERE device=? AND boot=?", (device,boot)).fetchone()
        return row[0] if row else 0

    def versions(self, device):
        # First ten samples in the 30-90s window. Keep missing observations explicit.
        rows = self.db.execute("""SELECT firmware,image,min(received) AS first_seen FROM samples
            WHERE device=? GROUP BY image ORDER BY first_seen DESC""",(device,))
        for row in rows:
            samples = [json.loads(x[0]) for x in self.db.execute("""SELECT payload FROM samples
                WHERE device=? AND image=? AND uptime BETWEEN 30000000 AND 90000000
                ORDER BY received LIMIT 10""",(device,row["image"]))]
            values = []
            for k in METRICS:
                if k.startswith("cpu"):
                    series = [s["cpu"][int(k[-1])] / 10 for s in samples if s["cpu"][int(k[-1])] >= 0]
                else:
                    series = [s[k][0] for s in samples if s[k][1]]
                values.append(sum(series)/10 if len(series)==10 else None)
            yield row["firmware"], row["image"], row["first_seen"], len(samples), values


class Discovery(ServiceListener):
    def __init__(self, send):
        self.send = send

    def update_service(self, zc, kind, name):
        if not name.lower().startswith("p4jk-"):
            return
        info = zc.get_service_info(kind,name,timeout=1500)
        if info and info.port == 8443:
            for addr in info.parsed_addresses(IPVersion.V4Only):
                self.send("found",(name,addr))

    add_service = update_service

    def remove_service(self, zc, kind, name):
        self.send("gone",name)


class Client:
    def __init__(self, db_path, history_class):
        self.path = db_path
        self.history_class = history_class
        self.notifications = queue.Queue(maxsize=64)
        self.closing = threading.Event()
        self.cancel = threading.Event()
        self.worker = None
        self.devices = {}
        self.port = 8443
        self.discovery = None
        self.trust = threading.Event()

    def send(self, kind, value):
        while not self.closing.is_set():
            try:
                self.notifications.put((kind,value), timeout=.25)
                return
            except queue.Full:
                continue

    def discover(self):
        if self.discovery and self.discovery.is_alive():
            return
        def search():
            try:
                with Zeroconf(ip_version=IPVersion.V4Only) as zc:
                    browser = ServiceBrowser(zc,TYPE,Discovery(self.send))
                    self.closing.wait()
                    browser.cancel()
            except Exception:
                self.send("discovery","发现服务不可用，请输入 IP")
        self.discovery = threading.Thread(target=search, daemon=True)
        self.discovery.start()

    @staticmethod
    def local_ip(address):
        ip = ipaddress.IPv4Address(address.strip())
        if ip.is_multicast or ip.is_unspecified or ip.is_reserved or not ip.is_private:
            raise ValueError("请输入局域网 IPv4 地址")
        return str(ip)

    def start(self, address, remembered=None):
        ip = self.local_ip(address)
        if self.worker and self.worker.is_alive():
            raise ValueError("请先断开当前连接")
        self.cancel.clear()
        self.trust.clear()
        self.worker = threading.Thread(target=self.run,args=(ip,remembered),daemon=True)
        self.worker.start()

    def run(self, address, remembered=None):
        history = None
        try:
            history = self.history_class(self.path)
            store = Store(history)
            wait = 5
            token = secrets.token_hex(32)
            expected_pin, device = remembered or (None, None)
            alternate = False
            while not self.cancel.is_set():
                try:
                    target = address
                    if device and alternate:
                        candidate = self.devices.get(f"p4jk-{device}.{TYPE}".lower())
                        if candidate:
                            try:
                                target = self.local_ip(candidate)
                            except ValueError:
                                pass
                    alternate = not alternate
                    self.send("state","正在连接 " + target)
                    context = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
                    context.check_hostname = False
                    # Pin the DER certificate before sending any remembered credential.
                    context.verify_mode = ssl.CERT_NONE
                    with connect(f"wss://{target}:{self.port}/v1/live", ssl=context, proxy=None,
                                 compression=None, open_timeout=5, close_timeout=1,
                                 ping_interval=None, max_size=2048, max_queue=24) as ws:
                        pin = hashlib.sha256(ws.socket.getpeercert(binary_form=True)).hexdigest()
                        if expected_pin and pin != expected_pin:
                            self.send("state","证书不匹配，未发送凭据，5 秒后重试原设备")
                            self.cancel.wait(wait)
                            continue
                        expected_pin = pin
                        peer = store.db.execute("SELECT secret,device FROM peers WHERE pin=?", (pin,)).fetchone()
                        if device and (not peer or peer[1] != device):
                            self.send("state","设备绑定已变更，请手动连接")
                            return
                        if peer:
                            token = protect(peer[0],True).decode("ascii")
                        code = code_for(pin,token)
                        boot, cursor = "0"*16, 0
                        paired = bool(peer)
                        if not paired:
                            self.send("pair",code)
                        deadline = time.monotonic() + 60
                        while not self.cancel.is_set():
                            start = time.monotonic()
                            ws.send(f"{token} {boot} {cursor}")
                            events = []
                            for _ in range(17):
                                data = ws.recv(timeout=5)
                                if data in ("PAIR","BUSY"):
                                    if time.monotonic() > deadline:
                                        self.send("state","配对超时，请重新连接")
                                        return
                                    self.send("pair",code if data == "PAIR" else 0)
                                    break
                                if data in ("TRACE_ERROR","SAVE_FAILED"):
                                    self.send("state","设备记录读取或配对保存失败")
                                    return
                                obj = json.loads(data)
                                if obj.get("type") != "sample":
                                    events.append(obj)
                                    continue
                                check_sample(obj)
                                elapsed = (time.monotonic()-start)*1000
                                if peer and peer[1] != obj["device"]:
                                    raise ValueError("identity")
                                if not paired:
                                    self.trust.clear()
                                    self.send("confirm",code)
                                    while not self.trust.wait(.2):
                                        if self.cancel.is_set() or time.monotonic()>deadline:
                                            self.send("state","绑定已取消或超时")
                                            return
                                    with store.db:
                                        store.db.execute("INSERT OR REPLACE INTO peers VALUES(?,?,?)",
                                                         (pin,protect(token.encode("ascii")),obj["device"]))
                                    paired = True
                                if boot != obj["boot"]:
                                    boot = obj["boot"]
                                    cursor = store.cursor(obj["device"],boot)
                                store.save(obj,events,elapsed)
                                cursor = max(cursor,obj["cursor"])
                                if device is None or target != address or remembered:
                                    device = obj["device"]
                                    address = target
                                    remembered = None
                                    with store.db:
                                        store.db.executemany("INSERT OR REPLACE INTO monitor_settings VALUES(?,?)",
                                                             [("ip",address),("last_pin",pin)])
                                    self.send("address",address)
                                alternate = True
                                deadline = time.monotonic() + 60
                                self.send("sample",(obj,elapsed,len(events)))
                                break
                            else:
                                raise ValueError("batch")
                            self.cancel.wait(max(0,1-(time.monotonic()-start)))
                except sqlite3.Error:
                    raise
                except (KeyError,TypeError,ValueError,AttributeError,OverflowError):
                    self.send("state","设备数据或身份无效，已停止接收")
                    return
                except Exception:
                    self.send("state",f"连接中断，数据过期，{wait} 秒后重试")
                    self.cancel.wait(wait)
        except sqlite3.Error:
            self.send("state","数据库读写失败，已停止接收")
        finally:
            if history:
                history.db.close()
            self.send("stopped",None)
