"""COM telemetry with a bounded mode/receipt heartbeat. No network sockets."""
from pathlib import Path
import json
import msvcrt
import queue
import re
import sqlite3
import threading
import time
import uuid

import serial
import memory_details
from serial.tools import list_ports

CACHE = Path(__file__).resolve().parents[1] / ".cache"
STAGES = ("app_main / PSRAM 就绪","LVGL 初始化","显示注册","触摸注册","面板就绪",
          "WiFi 启动前","WiFi 初始化后","首次获得 IP","开机 30 秒")
METRICS = ("cpu0", "cpu1", "ram", "dma", "psram", "flash")
RESET_NAMES = ("未知复位", "上电", "外部复位", "软件复位", "程序异常", "中断看门狗",
               "任务看门狗", "其他看门狗", "深睡唤醒", "欠压", "SDIO 复位", "USB 复位",
               "JTAG 复位", "eFuse 错误", "电源毛刺", "CPU 锁死")
PANIC_WINDOW = 3.0
WDT_WINDOW = 30.0
LINK_WINDOW = 60.0
# Loss classes are counted separately instead of one generic error counter.
LOSS_KINDS = ("invalid","overflow","gap")


def reset_info(code):
    name = RESET_NAMES[code] if code < len(RESET_NAMES) else "未知复位"
    return f"{name} ({code})", code not in (1, 2, 3, 8, 10, 11, 12)


def check_sample(s):
    if not isinstance(s, dict) or set(s) - {"display","timing","monitor","reset","scene","gps","map_draw"} != set(
        "v type device boot firmware image seq uptime rssi cpu ram dma psram flash cursor".split()
    ) or s["type"] != "sample" or s["v"] != 1:
        raise ValueError("sample")
    if "gps" in s:
        g = s["gps"]
        if (type(g) is not list or len(g)!=5 or any(type(i) is not int for i in g)
                or not 0<=g[0]<=7 or min(g[1:3]) < -1 or g[3]<0 or not -1<=g[4]<=g[3]):
            raise ValueError("gps")
    if "scene" in s:
        scene = s["scene"]
        if (not isinstance(scene,list) or len(scene)!=2 or any(type(n)!=int for n in scene)
                or not 1<=scene[0]<=255 or not 0<=scene[1]<=3):
            raise ValueError("scene")
    if "reset" in s and (type(s["reset"]) != int or not 0 <= s["reset"] <= 255):
        raise ValueError("reset")
    if "monitor" in s:
        info = s["monitor"]
        if (type(info) is not list or len(info)!=3 or any(type(v)!=int for v in info)
                or info[0] not in (1,2) or not 0<=info[1]<=3 or not 0<=info[2]<2**32):
            raise ValueError("monitor")
    if "map_draw" in s:
        parts = s["map_draw"]
        if ("display" not in s or type(parts) is not list or len(parts) not in (10,16) or
                any(type(x)!=int or not 0 <= x < 2**32 for x in parts)):
            raise ValueError("map_draw")
    if "timing" in s:
        timing = s["timing"]
        if ("display" not in s or type(timing) is not list or len(timing)!=6 or
                any(type(x)!=int or not 0 <= x < 2**32 for x in timing)):
            raise ValueError("timing")
    if "display" in s:
        p = s["display"]
        if (type(p) is not list or len(p)!=9 or
                any(type(x)!=int or not (-1 if i in (2,8) else 0) <= x < 2**32 for i,x in enumerate(p))
                or not p[0] or p[6]>p[1] or p[8]>1):
            raise ValueError("display")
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


def gps_summary(s):
    if "gps" not in s:
        return "GPS  未采集"
    state, used, visible, elapsed, first = s["gps"]
    if not state:
        return "GPS  未启用"
    label = ("", "等待串口数据", "搜星中", "已定位", "2D 定位", "3D 定位", "定位丢失", "串口异常")[state]
    duration = f"首次定位 {first/1000:.1f} 秒" if first>=0 else f"已等待 {elapsed/1000:.1f} 秒"
    return (f"GPS  {label}    使用 {used if used>=0 else '—'} 颗    "
            f"可见 {visible if visible>=0 else '—'} 颗    {duration}")


def map_draw_summary(sample):
    """Wall time per sample. Image subtotals are part of draw, waits part of flush."""
    values = sample.get("map_draw")
    if values is None:
        return ""
    labels = ("瓦片","画布","缩放","旋转","旋转缩放","预览")
    duration = sample["display"][0]/1e6
    stages = "  ".join(f"{key} {value/1000:.1f}" for key,value in zip(labels,values))
    other = sample["display"][3] - sum(values[:6]) - sum(values[10:])
    rest = f"{other/1000:.1f}" if other>=0 else "时段重叠"
    pack,capture,ppa,wait = (value/1000 for value in values[6:10])
    extra = "  ".join(f"{k} {v/1000:.1f}" for k,v in zip(("填充","透明","文字","图层","其它图片","边框阴影"),values[10:]))
    return (f"地图 {duration:.2f}s 内耗时 (ms)  {stages}  其余绘制 {rest}  ｜  拼图 {pack:.1f}  生成预览 {capture:.1f}"
            f"  PPA缩放 {ppa:.1f}  ｜  刷屏等待 {wait:.1f}" + ("\n"+extra if extra else ""))


def display_summary(samples):
    # Weight rates by observation time, costs by completed frames.
    rows = [s["display"] for s in samples if "display" in s]
    if not rows or len(rows) != len(samples):
        return None
    us,frames,sync,draw,flush,pixels,slow,_,_ = map(sum,zip(*rows))
    locations = {(p[7],p[8]) for p in rows}
    size,where = next(iter(locations)) if len(locations)==1 else (0,-1)
    return (frames*1e6/us, sync*1e6/us if all(p[2]>=0 for p in rows) else None,
            draw/1000/frames if frames else None, flush/1000/frames if frames else None,
            pixels*100/(1024*600*frames) if frames else None, slow, size, where)


SCENES = ("切换中或配网页面", "冷启动 · WiFi 未开启", "预热 · WiFi 已关闭", "WiFi 已联网")
WINDOW = 30
SETTLE = 5


def condition(s):
    if "scene" not in s or "monitor" not in s:
        return None, "旧数据 · 条件未知"
    layout,radio = s["scene"]
    mode,flags,_ = s["monitor"]
    if layout not in (1,4):
        return None, "未识别的显示场景"
    if not radio:
        return None, SCENES[0]
    if flags:
        return None, "监控缓存异常"
    if s["uptime"] < 30000000:
        return None, "等待开机满 30 秒"
    if "display" not in s or s["display"][8] < 0 or not s["display"][7]:
        return None, "绘制缓冲配置缺测"
    size,ext = s["display"][7:]
    label = f"{SCENES[radio]} · {('普通','明细')[mode-1]} · {'桌面' if layout == 4 else '诊断页'} 1024×600 RGB888 180° · "
    return (layout,radio,mode,size,ext), label + f"{'PSRAM' if ext else '内部'} {size} B"


def resource_summary(samples):
    result = {}
    def stats(name,series,unit):
        valid = len(series)==WINDOW
        result[name+" 平均"] = [sum(series)/WINDOW if valid else None,unit]
        result[name+" 峰值"] = [max(series) if valid else None,unit]
    for core in range(2):
        stats(f"CPU{core}",[s["cpu"][core]/10 for s in samples if s["cpu"][core]>=0],"%")
    for key in ("ram","dma","psram"):
        name = key.upper()
        rows = [s[key] for s in samples if s[key][1]]
        stats(name,[r[0] for r in rows],"B")
        result[name+" 平均占用率"] = [sum(100*r[0]/r[1] for r in rows)/WINDOW if len(rows)==WINDOW else None,"%"]
        result[name+" 最低空闲"] = [min(r[1]-r[0] for r in rows) if len(rows)==WINDOW else None,"B"]
        result[name+" 最大连续块下限"] = [min(r[2] for r in rows) if len(rows)==WINDOW else None,"B"]
    used,total,_ = samples[-1]["flash"]
    result["Flash 固件"] = [used if total else None,"B"]
    result["应用分区容量"] = [total or None,"B"]
    result["应用分区占用"] = [100*used/total if total else None,"%"]
    perf = display_summary(samples)
    for i,(name,unit) in enumerate((("LVGL 帧率","FPS"),("屏幕刷新率","Hz"),("绘制","ms/帧"),
                                     ("刷屏","ms/帧"),("刷新面积","%"),("慢帧","帧"))):
        result[name] = [perf[i] if perf else None,unit]
    return result


def differences(current, previous):
    changes = {}
    for name,(value,unit) in current.items():
        old = previous.get(name,(None,unit))[0]
        delta = value-old if value is not None and old is not None else None
        relative = 100*delta/old if delta is not None and old and unit!="%" else None
        changes[name] = (old,value,delta,relative,unit)
    return changes


class Store:
    def __init__(self, history):
        self.history = history
        history.db.execute("PRAGMA journal_mode=WAL")
        self.db = history.db
        self.reset_capture()
        self.db.executescript("""
            CREATE TABLE IF NOT EXISTS baselines(
                device TEXT, boot TEXT, firmware TEXT, image TEXT, profile TEXT, label TEXT,
                received INTEGER, first_seq INTEGER, last_seq INTEGER, start_us INTEGER, end_us INTEGER,
                summary TEXT, PRIMARY KEY(device,boot,image,profile));
            CREATE INDEX IF NOT EXISTS baseline_lookup ON baselines(device,profile,received);
            CREATE TABLE IF NOT EXISTS baseline_changes(
                device TEXT, boot TEXT, profile TEXT, image TEXT, previous_boot TEXT,
                previous_image TEXT, changes TEXT, PRIMARY KEY(device,boot,profile,image));
            CREATE TABLE IF NOT EXISTS faults(
                device TEXT, boot TEXT, kind TEXT, received INTEGER, firmware TEXT, image TEXT,
                reason TEXT, abnormal INTEGER, core INTEGER, registers TEXT, snapshot TEXT,
                UNIQUE(device,boot,kind));
            CREATE INDEX IF NOT EXISTS faults_time ON faults(received);
            CREATE INDEX IF NOT EXISTS op_filters ON operations(device,boot,app,module,action);
            CREATE TABLE IF NOT EXISTS monitor_settings(name TEXT PRIMARY KEY,value TEXT);
            CREATE TABLE IF NOT EXISTS block_parts(
                device TEXT, boot TEXT, us INTEGER, part INTEGER, total INTEGER, data TEXT,
                PRIMARY KEY(device,boot,us,part));
            CREATE TABLE IF NOT EXISTS task_parts(
                device TEXT, boot TEXT, us INTEGER, part INTEGER, payload TEXT,
                PRIMARY KEY(device,boot,us,part));
            CREATE TABLE IF NOT EXISTS startup(
                device TEXT, boot TEXT, stage INTEGER, us INTEGER, payload TEXT,
                PRIMARY KEY(device,boot,stage));
            CREATE TABLE IF NOT EXISTS samples(
                device TEXT, boot TEXT, seq INTEGER, image TEXT, firmware TEXT, uptime INTEGER,
                received INTEGER, latency REAL, payload TEXT, PRIMARY KEY(device,boot,seq));
            CREATE INDEX IF NOT EXISTS by_version ON samples(device,image,received);
            CREATE TABLE IF NOT EXISTS confirmed(device TEXT, boot TEXT, seq INTEGER,
                PRIMARY KEY(device,boot));
            CREATE TABLE IF NOT EXISTS receipts(device TEXT, boot TEXT, cursor INTEGER,
                PRIMARY KEY(device,boot));
            CREATE TABLE IF NOT EXISTS losses(
                device TEXT, boot TEXT, kind TEXT, received INTEGER, count INTEGER, detail TEXT,
                PRIMARY KEY(device,boot,kind));
            CREATE INDEX IF NOT EXISTS losses_time ON losses(received);
        """)
        # Existing databases keep their original rows and reset uniqueness.
        with self.db:
            self.db.execute("BEGIN IMMEDIATE")
            columns = {r[1] for r in self.db.execute("PRAGMA table_info(faults)")}
            for name in ("event_id","detail","link_boot"):
                if name not in columns:
                    self.db.execute(f"ALTER TABLE faults ADD COLUMN {name} TEXT")
            self.db.execute("CREATE UNIQUE INDEX IF NOT EXISTS panic_event ON faults(event_id)")

    def reset_capture(self):
        self.latest = self.panic_id = self.dump_core = None
        self.window = []
        self.progress = "等待采样"
        self.panic_key = None
        self.sample_time = self.panic_time = self.wdt_time = 0
        self.wdt_id = None
        self.loss_identity = None

    def loss(self, kind, detail):
        # Count one loss of the given class for the current session.
        identity = self.loss_identity
        if identity is None or kind not in LOSS_KINDS:
            return
        with self.db:
            self.db.execute("""INSERT INTO losses(device,boot,kind,received,count,detail)
                VALUES(?,?,?,?,1,?)
                ON CONFLICT(device,boot,kind) DO UPDATE SET
                count=count+excluded.count, received=excluded.received, detail=excluded.detail""",
                (*identity,kind,time.time_ns(),detail))

    def gap(self, sample):
        # A jump in seq means records were missed; attribute only to the same boot.
        previous = self.latest
        if not previous or (previous["device"],previous["boot"]) != (sample["device"],sample["boot"]):
            return 0
        return max(0, sample["seq"] - previous["seq"] - 1)

    def capture(self, raw):
        # Keep only known panic categories and addresses, never raw console text.
        if b"Rebooting..." in raw or b"ESP-ROM:" in raw:
            self.reset_capture()
        now = time.monotonic()
        header = re.search(rb"Guru Meditation Error:\s*Core\s+([01])\s+panic'ed\s*\(([^)\r\n]{1,160})\)", raw)
        abort = re.search(rb"abort\(\) was called at PC (0x[0-9a-fA-F]{1,8}) on core ([01])\b", raw)
        dump = re.search(rb"Core\s+([01]) register dump:", raw)
        special = None
        if b"assert failed:" in raw:
            special = "断言失败"
            site = re.search(rb"([A-Za-z0-9_.-]{1,64}\.(?:c|cpp|h|hpp)):(\d{1,6})\b", raw.split(b"assert failed:",1)[1])
            if site:
                special += " " + site[0].decode("ascii")
        elif b"A stack overflow in task " in raw:
            special = "任务栈溢出"
            task = raw.split(b"A stack overflow in task ",1)[1].split(b" ",1)[0]
            if task in (b"map_load",b"map_decode",b"tdt_http",b"lvgl",b"main"):
                special += " " + task.decode("ascii")
        elif b"CORRUPT HEAP:" in raw:
            special = "堆损坏"
        elif dump and not (self.panic_id and now-self.panic_time < PANIC_WINDOW):
            special = "仅收到寄存器转储"
        if header or abort or special:
            core = int(header[1] if header else abort[2]) if header or abort else None
            reason = "程序异常" if header else "abort " + abort[1].decode() if abort else special
            category = header[2].lower() if header else b""
            for token, label in ((b"interrupt wdt", "中断看门狗"), (b"task wdt", "任务看门狗"),
                                 (b"stack overflow", "栈溢出"), (b"stack protection", "栈溢出"),
                                 (b"illegal instruction", "非法指令"), (b"load access fault", "读取异常"),
                                 (b"store access fault", "写入异常"), (b"double exception", "CPU 锁死"),
                                 (b"unhandled debug", "调试异常"), (b"cache error", "缓存异常")):
                if token in category:
                    reason = label
                    break
            # No boot ID in a panic header. A recent sample is context only.
            key = (core,reason,category)
            if self.panic_id and self.panic_key == key and now-self.panic_time < PANIC_WINDOW:
                self.dump_core = core
                return
            event_id = uuid.uuid4().hex
            s = self.latest if now-self.sample_time < PANIC_WINDOW else None
            with self.db:
                self.db.execute("""INSERT INTO faults
                    (event_id,kind,received,reason,abnormal,core,snapshot)
                    VALUES(?,'panic',?,?,1,?,?)""",
                    (event_id,time.time_ns(),reason,core,json.dumps(s) if s else None))
            self.panic_id, self.panic_key, self.panic_time = event_id, key, now
            self.latest = None
            self.dump_core = core
            self.wdt_id = None
            if not dump:
                return
        wdt_header = re.search(rb"Task watchdog got triggered\.", raw)
        wdt_task = re.search(rb" - ([\w.-]{1,32}) \(CPU ([01](?:/1)?)\)", raw)
        if wdt_header:
            # Non-fatal TWDT warning. No boot ID in this line either.
            if self.wdt_id and now-self.wdt_time < WDT_WINDOW:
                self.wdt_time = now
                return
            event_id = uuid.uuid4().hex
            s = self.latest if now-self.sample_time < PANIC_WINDOW else None
            with self.db:
                self.db.execute("""INSERT INTO faults
                    (event_id,kind,received,reason,abnormal,snapshot)
                    VALUES(?,'wdt',?,'任务看门狗告警',1,?)""",
                    (event_id,time.time_ns(),json.dumps(s) if s else None))
            self.wdt_id, self.wdt_time = event_id, now
            self.panic_id = None
            return
        if wdt_task and self.wdt_id and now-self.wdt_time < WDT_WINDOW:
            self.wdt_time = now
            item = f"{wdt_task[1].decode()} (CPU {wdt_task[2].decode()})"
            with self.db:
                row = self.db.execute("SELECT detail FROM faults WHERE event_id=?", (self.wdt_id,)).fetchone()
                old = row[0] if row and row[0] else ""
                if item not in old.split(", "):
                    self.db.execute("UPDATE faults SET detail=? WHERE event_id=?",
                                    (", ".join(x for x in (old, item) if x), self.wdt_id))
            return
        if self.panic_id is not None and now-self.panic_time < PANIC_WINDOW:
            if dump:
                self.dump_core = int(dump[1])
                if self.panic_key[0] is None:
                    with self.db:
                        self.db.execute("UPDATE faults SET core=? WHERE event_id=? AND core IS NULL",
                                        (self.dump_core,self.panic_id))
            regs = re.search(rb"MEPC\s*:\s*(0x[\da-fA-F]{8})\s+RA\s*:\s*(0x[\da-fA-F]{8})"
                             rb"\s+SP\s*:\s*(0x[\da-fA-F]{8})\b", raw)
            if regs:
                values = "  ".join(f"{k}={v.decode()}" for k,v in zip(("MEPC","RA","SP"),regs.groups()))
                with self.db:
                    self.db.execute("UPDATE faults SET registers=? WHERE event_id=? AND core IS ? AND registers IS NULL",
                                    (values,self.panic_id,self.dump_core))

            cause = re.search(rb"MCAUSE\s*:\s*(0x[\da-fA-F]{8})\s+MTVAL\s*:\s*(0x[\da-fA-F]{8})\b", raw)
            if cause:
                text = "MCAUSE={} MTVAL={}".format(*(x.decode() for x in cause.groups()))
                with self.db:
                    self.db.execute("UPDATE faults SET detail=? WHERE event_id=? AND core IS ? AND detail IS NULL",
                                    (text,self.panic_id,self.dump_core))

    def collect(self, s, received):
        profile,label = condition(s)
        if profile is None:
            self.window.clear()
            self.progress = label
            return
        key = (s["device"],s["boot"],s["image"],json.dumps(profile))
        restart = ""
        if self.window:
            prev = self.window[-1]
            if any(prev[k]!=s[k] for k in ("device","boot","firmware","image")) or condition(prev)[0]!=profile:
                restart = " · 条件变化"
            elif s["seq"]!=prev["seq"]+1 or not 800000 <= s["uptime"]-prev["uptime"] <= 1500000:
                restart = " · 采样不连续"
            elif prev["cursor"]!=s["cursor"]:
                restart = " · 操作记录变化"
            if restart:
                self.window.clear()
        if not self.window and self.db.execute("""SELECT 1 FROM baselines
                WHERE device=? AND boot=? AND image=? AND profile=?""",key).fetchone():
            self.progress = label+" · 已归档"
            return
        self.window.append(s)
        count = len(self.window)-SETTLE
        if count < WINDOW:
            self.progress = label + restart + (f" · 稳定观察 {len(self.window)}/{SETTLE}" if count<=0
                                     else f" · 采集 {count}/{WINDOW}")
            return
        rows = self.window[SETTLE:]
        first = rows[0]
        previous = self.db.execute("""SELECT boot,image,summary FROM baselines
            WHERE device=? AND profile=? AND image<>? ORDER BY received DESC LIMIT 1""",
            (s["device"],key[3],s["image"])).fetchone()
        summary = resource_summary(rows)
        self.db.execute("""INSERT INTO baselines
            (device,boot,image,profile,firmware,label,received,first_seq,last_seq,start_us,end_us,summary)
            VALUES(?,?,?,?,?,?,?,?,?,?,?,?)""",(*key,s["firmware"],label,received,first["seq"],
            s["seq"],first["uptime"],s["uptime"],json.dumps(summary,ensure_ascii=False)))
        if previous:
            changes = differences(summary,json.loads(previous["summary"]))
            self.db.execute("""INSERT INTO baseline_changes
                (device,boot,image,profile,previous_boot,previous_image,changes) VALUES(?,?,?,?,?,?,?)""",
                (*key,previous["boot"],previous["image"],json.dumps(changes,ensure_ascii=False)))
        self.progress = label+" · 已归档"
        self.window.clear()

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
            reset_reason, reset_abnormal = reset_info(sample["reset"]) if "reset" in sample else (None, False)
            if "reset" in sample and (not self.latest or self.latest["boot"] != sample["boot"]
                                      or self.latest["device"] != sample["device"] or "reset" not in self.latest):
                self.db.execute("""INSERT OR IGNORE INTO faults
                    (device,boot,kind,received,firmware,image,reason,abnormal)
                    VALUES(?,?,'reset',?,?,?,?,?)""",
                    (*identity,time.time_ns(),sample["firmware"],sample["image"],reset_reason,reset_abnormal))
            if reset_abnormal:
                # Later evidence only: attach the most recent unlinked crash/warning event to this boot.
                recent = self.db.execute("""SELECT rowid FROM faults
                    WHERE kind IN ('panic','wdt') AND link_boot IS NULL AND received>=?
                    AND (device IS NULL OR device=?) ORDER BY received DESC,rowid DESC LIMIT 1""",
                    (time.time_ns()-int(LINK_WINDOW*1e9),sample["device"])).fetchone()
                if recent:
                    self.db.execute("UPDATE faults SET link_boot=? WHERE rowid=?", (sample["boot"],recent[0]))
            received = time.time_ns()
            missed = self.gap(sample)
            inserted = self.db.execute("INSERT OR IGNORE INTO samples VALUES(?,?,?,?,?,?,?,?,?)",
                            (*identity,sample["seq"],sample["image"],sample["firmware"],sample["uptime"],
                             received,latency,json.dumps(sample)))
            if inserted.rowcount:
                self.collect(sample,received)
            if missed:
                with self.db:
                    total = self.db.execute("SELECT count FROM losses WHERE device=? AND boot=? AND kind='gap'",
                                            identity).fetchone()
                    total = (total[0] if total else 0) + missed
                    self.db.execute("""INSERT INTO losses(device,boot,kind,received,count,detail)
                        VALUES(?,?,'gap',?,?,?)
                        ON CONFLICT(device,boot,kind) DO UPDATE SET
                        count=excluded.count, received=excluded.received,
                        detail=excluded.detail""",
                        (*identity,received,total,
                         f"累计 {total} 条 · 最近序号 {self.latest['seq']+1}～{sample['seq']-1} 共 {missed} 条"))
            self.db.execute("INSERT INTO receipts VALUES(?,?,?) ON CONFLICT(device,boot) DO UPDATE SET cursor=max(cursor,excluded.cursor)", (*identity,sample["cursor"]))
        self.latest = sample
        self.loss_identity = identity
        self.sample_time = time.monotonic()
        self.panic_id = None

    def cursor(self, device, boot):
        row = self.db.execute("SELECT cursor FROM receipts WHERE device=? AND boot=?", (device,boot)).fetchone()
        return row[0] if row else 0

    def versions(self, device, with_display=False):
        # First ten samples in the 30-90s window. Keep missing observations explicit.
        rows = self.db.execute("""SELECT firmware,image,min(received) AS first_seen FROM samples
            WHERE device=? GROUP BY image ORDER BY first_seen DESC""",(device,))
        for row in rows:
            # Never combine short runs from separate boots into a baseline.
            samples = [json.loads(x[0]) for x in self.db.execute("""WITH windowed AS (
                SELECT boot,received,payload FROM samples
                WHERE device=? AND image=? AND uptime BETWEEN 30000000 AND 90000000)
                SELECT payload FROM windowed WHERE boot=(SELECT boot FROM windowed GROUP BY boot
                    ORDER BY min(count(*),10) DESC,min(received) ASC LIMIT 1)
                ORDER BY received LIMIT 10""",(device,row["image"]))]
            values = []
            for k in METRICS:
                if k.startswith("cpu"):
                    series = [s["cpu"][int(k[-1])] / 10 for s in samples if s["cpu"][int(k[-1])] >= 0]
                else:
                    series = [s[k][0] for s in samples if s[k][1]]
                values.append(sum(series)/10 if len(series)==10 else None)
            result = row["firmware"], row["image"], row["first_seen"], len(samples), values
            if with_display:
                result += (display_summary(samples) if len(samples)==10 else None,)
            yield result


    def missing_events(self, identity, unavailable):
        received = self.db.execute("""SELECT count(*) FROM operations
            WHERE device=? AND boot=? AND seq<=?""",(*identity,unavailable)).fetchone()[0]
        return unavailable-received

    def control(self, mode, identity=None):
        # Sample.cursor only says the device sent an event. Advance on durable
        # operation rows, stopping at holes unless the ring reports eviction.
        ack = missing = 0
        boot = "0"*16
        if identity:
            boot = identity[1]
            if mode:
                row = self.db.execute("SELECT seq FROM confirmed WHERE device=? AND boot=?",identity).fetchone()
                ack = prior = row[0] if row else 0
                for seq,lost in self.db.execute(
                        "SELECT seq,lost FROM operations WHERE device=? AND boot=? AND seq>? ORDER BY seq",
                        (*identity,ack)):
                    if seq-1-lost > ack:
                        break
                    ack = seq
                if ack!=prior:
                    with self.db:
                        self.db.execute("INSERT OR REPLACE INTO confirmed VALUES(?,?,?)",(*identity,ack))
                missing = (1<<len(STAGES))-1
                for stage, in self.db.execute("SELECT stage FROM startup WHERE device=? AND boot=?",identity):
                    missing &= ~(1<<stage)
        if mode not in (0,1,2) or not re.fullmatch("[0-9a-f]{16}",boot) or not 0<=ack<2**32:
            raise ValueError("invalid control")
        return f"@M1{mode}{boot}{ack:08x}{missing:03x}\n".encode("ascii")

    def accept(self, raw):
        marker = b"@P4JK "
        if marker not in raw:
            self.capture(raw)
            return None
        prefix, payload = raw.split(marker,1)
        if prefix:
            self.capture(prefix)
        try:
            obj = json.loads(payload)
        except (ValueError, RecursionError):
            # A panic can interrupt a UART frame before its terminating newline.
            self.capture(payload)
            raise
        if not isinstance(obj,dict):
            raise ValueError("invalid record")
        if obj.get("type") == "boot_cpu":
            return None  # Ignore legacy diagnostic frames without changing crash association.
        if (self.panic_id and "device" in obj and "boot" in obj) or (
                self.latest and (obj.get("device"),obj.get("boot")) != (self.latest["device"],self.latest["boot"])):
            self.reset_capture()
        if obj.get("type") == "sample":
            self.save(obj,[],None)
            return ("sample",obj)
        if obj.get("type") == "blocks":
            return memory_details.accept_blocks(self.db, obj)
        if obj.get("type") == "tasks":
            return memory_details.accept(self.db, obj)
        if obj.get("type") == "stage":
            if (set(obj) != set("v type device boot stage us used free largest".split())
                    or obj["v"] != 1 or not re.fullmatch("[0-9a-f]{12}",obj["device"])
                    or not re.fullmatch("[0-9a-f]{16}",obj["boot"])
                    or type(obj["stage"]) != int or not 0 <= obj["stage"] < len(STAGES)
                    or type(obj["us"]) != int or not 0 <= obj["us"] < 2**63):
                raise ValueError("invalid stage")
            for k in ("used","free","largest"):
                if not isinstance(obj[k],list) or len(obj[k]) != 3 or any(
                        type(x) != int or not 0 <= x < 2**32 for x in obj[k]):
                    raise ValueError("invalid stage memory")
            with self.db:
                self.db.execute("INSERT OR IGNORE INTO startup VALUES(?,?,?,?,?)",
                                (obj["device"],obj["boot"],obj["stage"],obj["us"],json.dumps(obj)))
            return None
        if self.history.ingest([json.dumps(obj)]):
            return ("events",(obj["device"],obj["boot"]))
        return None


def ports():
    return [entry.device for entry in list_ports.comports() if re.fullmatch(r"COM[1-9]\d*",entry.device)]


def locate(preferred, known):
    if not known:
        return preferred
    matches = [e.device for e in list_ports.comports()
               if e.serial_number and f"{e.vid}/{e.pid}/{e.serial_number}" == known]
    return matches[0] if len(matches) == 1 else preferred


def flash_active(lock):
    # Byte 0 belongs to the build/flash process. Byte 1 covers the open serial handle.
    lock.seek(0)
    try:
        msvcrt.locking(lock.fileno(),msvcrt.LK_NBLCK,1)
    except PermissionError:
        return True
    lock.seek(0)
    msvcrt.locking(lock.fileno(),msvcrt.LK_UNLCK,1)
    return False


class Client:
    def __init__(self, db_path, history_class):
        self.path = db_path
        self.history_class = history_class
        self.notifications = queue.Queue(maxsize=64)
        self.closing = threading.Event()
        self.cancel = threading.Event()
        self.worker = None
        self.details = threading.Event()

    def send(self, kind, value):
        while not self.cancel.is_set() and not self.closing.is_set():
            try:
                self.notifications.put((kind,value), timeout=.1)
                return
            except queue.Full:
                continue

    def start(self, address):
        port = address.strip().upper()
        if not re.fullmatch(r"COM[1-9]\d*",port):
            raise ValueError("请输入串口名，例如 COM6")
        if self.worker and self.worker.is_alive():
            raise ValueError("请先断开当前连接")
        self.cancel.clear()
        self.worker = threading.Thread(target=self.run,args=(port,),daemon=True)
        self.worker.start()

    def receive(self, store, port, lock):
        lock.seek(1)
        msvcrt.locking(lock.fileno(),msvcrt.LK_NBLCK,1)
        if flash_active(lock):
            return
        self.send("address",port)
        link = serial.Serial(port=None,baudrate=921600,timeout=.15,write_timeout=.25)
        link.dtr = link.rts = False
        link.port = port
        link.open()
        store.reset_capture()
        identity = None
        def transmit(mode):
            packet = store.control(mode,identity)
            if link.write(packet) != len(packet):
                raise OSError("incomplete monitor command")
        try:
            self.send("state",port+" 已打开，等待 P4 数据")
            pending = bytearray()
            last = time.monotonic()
            verified = False
            errors = {"invalid":0,"overflow":0}
            deadline = previous_mode = 0
            while not self.cancel.is_set() and not flash_active(lock):
                mode = 2 if self.details.is_set() else 1
                now = time.monotonic()
                if now>=deadline or mode!=previous_mode:
                    if now-last > 3:
                        identity = None
                        store.latest = None
                        store.window.clear()
                    transmit(mode)
                    deadline,previous_mode = now+1,mode
                pending.extend(link.read(min(2048,link.in_waiting or 1)))
                while b"\n" in pending:
                    raw,_,rest = pending.partition(b"\n")
                    pending = rest
                    try:
                        result = store.accept(raw)
                    except (ValueError,TypeError,OverflowError,RecursionError):
                        errors["invalid"] += 1
                        store.loss("invalid", "无法解析的记录行")
                        self.send("state",f"{port} 无效记录 {errors['invalid']} 条，已跳过")
                        continue
                    if not result:
                        continue
                    kind,obj = result
                    if kind == "sample":
                        last = time.monotonic()
                        if identity != (obj["device"],obj["boot"]):
                            identity = obj["device"],obj["boot"]
                            deadline = 0
                        if not verified:
                            usb = next((f"{e.vid}/{e.pid}/{e.serial_number}" for e in list_ports.comports()
                                        if e.device == port and e.serial_number), "")
                            with store.db:
                                store.db.execute("INSERT OR REPLACE INTO monitor_settings VALUES('usb',?)",(usb,))
                                store.db.execute("INSERT OR REPLACE INTO monitor_settings VALUES('port',?)",(port,))
                            verified = True
                        self.send("sample",(obj,dict(errors)))
                        self.send("baseline",store.progress)
                    else:
                        self.send(kind,obj)
                if len(pending)>2048:
                    if b"@P4JK " in pending:
                        errors["overflow"] += 1
                        store.loss("overflow", "缓冲超过 2048 字节，已丢弃")
                        self.send("state",f"{port} 串口记录过长，已丢弃 {errors['overflow']} 条")
                    pending.clear()
                if time.monotonic()-last > 8:
                    raise TimeoutError("no sample")
        finally:
            try:
                transmit(0)
            finally:
                link.close()

    def run(self, port):
        history = None
        try:
            history = self.history_class(self.path)
            store = Store(history)
            CACHE.mkdir(exist_ok=True)
            paused = False
            preferred = port
            while not self.cancel.is_set():
                try:
                    saved = dict(store.db.execute("SELECT name,value FROM monitor_settings WHERE name IN ('port','usb')"))
                    port = locate(preferred, saved.get("usb") if saved.get("port") == preferred else None)
                    preferred = port
                    with (CACHE/f"flash-{port}.lock").open("a+b") as lock:
                        if flash_active(lock):
                            if not paused:
                                self.send("state",port+" 已让给编译刷写，等待恢复")
                            paused = True
                            self.cancel.wait(.4)
                            continue
                        paused = False
                        self.receive(store,port,lock)
                except OSError as exc:
                    reason = "未收到 P4 采样" if isinstance(exc,TimeoutError) else "串口不可用或被占用"
                    self.send("state",f"{port} {reason}，5 秒后重试")
                    self.cancel.wait(5)
        except (sqlite3.Error,OSError):
            self.send("state","数据库或串口锁不可用，监控已停止")
        finally:
            if history:
                history.db.close()
            if not self.closing.is_set():
                self.notifications.put(("stopped",None))
