"""COM protocol and flash coordination tests, using fake serial and a temporary DB."""
from pathlib import Path
import json
import tempfile
import threading
import time
import unittest
from unittest.mock import patch
from check_operations import History, line
import live


def sample(seq=1, image="1"*16, boot="0"*15+"1"):
    return dict(v=1,type="sample",device="000000000001",boot=boot,
                firmware="test",image=image,seq=seq,uptime=30000000+seq*1000000,
                rssi=-45,cpu=[230,420],ram=[10000,20000,9000],dma=[2000,4000,1100],
                psram=[3000,10000,6000],flash=[2000000,4194304,33554432],cursor=1)


def measured(seq,boot="a",image="1",radio=1,mode=1,**fields):
    obj = sample(seq,image*16,boot*16)
    obj.update(scene=[1,radio],monitor=[mode,0,0],
               display=[1000000,1,60,3000,2000,1024,0,153600,1])
    obj.update(fields)
    return obj


class MapDraw(unittest.TestCase):
    def test_map_draw(self):
        row=measured(1,scene=[3,1],display=[1000000,1,60,15000,2000,1024,0,153600,1],map_draw=[12300,100,200,300,400,500,600,700,800,900])
        live.check_sample(row)
        text=live.map_draw_summary(row)
        for word in ("瓦片 12.3","旋转缩放 0.4","生成预览 0.7","刷屏等待 0.9","其余绘制 1.2"):
            self.assertIn(word,text)
        self.assertEqual(live.map_draw_summary(sample()),"")
        newer=dict(row,map_draw=row["map_draw"]+[100]*6)
        live.check_sample(newer)
        self.assertIn("其余绘制 0.6",live.map_draw_summary(newer))
        self.assertIn("图层 0.1",live.map_draw_summary(newer))
        for bad in ([0]*9,[0]*11,[True]*10,[-1]*10,[2**32]*10,None):
            with self.assertRaises(ValueError):
                live.check_sample(dict(row,map_draw=bad))


class GPS(unittest.TestCase):
    def test_status(self):
        self.assertIn("未采集", live.gps_summary(sample()))
        for g, text in (([2,0,-1,4200,-1],"已等待 4.2"),([5,8,13,9900,3200],"首次定位 3.2"),
                        ([6,-1,-1,17000,3200],"定位丢失"),([0,-1,-1,0,-1],"未启用")):
            s=measured(1,gps=g)
            live.check_sample(s)
            self.assertIn(text,live.gps_summary(s))
        with self.assertRaises(ValueError):
            live.check_sample(measured(1,gps=[5,3,8,200,300]))


class Baselines(unittest.TestCase):
    def setUp(self):
        self.history = History(":memory:")
        self.db = self.history.db
        self.addCleanup(self.db.close)
        self.store = live.Store(self.history)

    def feed(self,seqs,**kw):
        for i in seqs:
            self.store.save(measured(i,**kw),[],None)

    def records(self):
        return list(self.db.execute("SELECT * FROM baselines ORDER BY rowid"))

    def test_archive(self):
        self.feed(range(1,35))
        self.feed([34])
        self.assertFalse(self.records())
        self.feed(range(35,80))
        row, = self.records()
        self.assertEqual((row["first_seq"],row["last_seq"]),(6,35))
        self.feed(range(1,36),boot="b",image="2",radio=2)
        self.feed(range(1,36),boot="c",image="3",mode=2)
        self.feed(range(1,36),boot="d",image="4",device="123456789abc")
        self.assertEqual(self.db.execute("SELECT count(*) FROM baseline_changes").fetchone()[0],0)
        self.feed(range(1,36),boot="e",image="5",ram=[11000,20000,8000],cpu=[260,-1])
        change, = self.db.execute("SELECT * FROM baseline_changes")
        self.assertEqual(change["previous_image"],"1"*16)
        diff = json.loads(change["changes"])
        self.assertEqual(diff["RAM 平均"][2:4],[1000,10])
        self.assertEqual(diff["RAM 最低空闲"][1],9000)
        self.assertEqual(diff["RAM 最大连续块下限"][1],8000)
        self.assertEqual(diff["CPU0 平均"][2],3)
        self.assertIsNone(diff["CPU1 峰值"][2])
        self.assertEqual(diff["屏幕刷新率"][1],60)
        self.assertEqual(diff["Flash 固件"][2],0)

    def test_discontinuities(self):
        self.feed(range(1,34))
        self.feed(range(35,60))
        self.feed(range(60,73),radio=0)
        self.feed(range(73,95),radio=3)
        self.feed(range(95,122),radio=3,mode=2)
        self.feed(range(122,145),radio=3,mode=2,cursor=2)
        self.store.reset_capture()
        self.feed(range(145,165),radio=3,mode=2,cursor=2)
        self.feed(range(165,185),boot="b",radio=3,mode=2,cursor=2)
        self.assertFalse(self.records())
        self.feed(range(185,200),boot="b",radio=3,mode=2,cursor=2)
        self.assertEqual(self.records()[0]["first_seq"],170)

    def test_manager_breaks_desktop_baseline(self):
        self.feed(range(1,30))
        self.feed(range(30,70),scene=[2,1])
        self.feed(range(70,104))
        self.assertFalse(self.records())
        self.feed([104])
        self.assertEqual(self.records()[0]["first_seq"],75)

    def test_resident_app_excluded_until_all_ended(self):
        self.feed(range(1,41),scene=[3,2])
        self.feed(range(41,81),scene=[2,2])
        self.assertFalse(self.records())
        self.feed(range(81,116),scene=[1,2])
        self.assertEqual(self.records()[0]["first_seq"],86)

    def test_unknown(self):
        for i in range(1,40):
            self.store.save(sample(i),[],None)
        self.assertIn("条件未知",self.store.progress)
        self.feed(range(1,40),scene=[2,1])
        self.feed(range(40,80),monitor=[1,1,0])
        self.assertFalse(self.records())
        for bad in (True,[1,False],[1,4],[],[0,2]):
            with self.assertRaises(ValueError):
                live.check_sample(measured(1,scene=bad))

    def test_profiles_and_time_gap(self):
        self.feed(range(1,30),uptime=29000000)
        self.assertIn("30 秒",self.store.progress)
        self.feed(range(30,51))
        self.feed([51],uptime=85000000)
        self.feed(range(52,80))
        self.assertFalse(self.records())
        for i,(radio,mode) in enumerate(((1,1),(2,1),(3,1),(1,2),(2,2),(3,2))):
            self.feed(range(80+i*35,115+i*35),radio=radio,mode=mode)
        self.assertEqual(len({r["profile"] for r in self.records()}),6)
        self.assertEqual(self.db.execute("SELECT count(*) FROM baseline_changes").fetchone()[0],0)

    def test_buffer_switch(self):
        self.feed(range(1,34))
        different = [1000000,2,60,2000,1000,1024,1,153600,0]
        self.feed(range(34,68),display=different)
        self.assertFalse(self.records())
        self.feed([68],display=different)
        self.assertEqual(self.records()[0]["first_seq"],39)
        self.assertEqual(json.loads(self.records()[0]["summary"])["慢帧"][0],30)

    def test_desktop_isolated_from_diagnostics(self):
        desktop, label = live.condition(measured(60,scene=[4,1]))
        diagnostics, _ = live.condition(measured(60))
        self.assertEqual(desktop[0],4)
        self.assertIn("桌面",label)
        self.assertNotEqual(desktop,diagnostics)
        self.assertIsNone(live.condition(measured(60,scene=[5,1]))[0])

    def test_firmware_scene_frame(self):
        import re
        base = Path(__file__).resolve().parents[1]/"firmware/components"
        src = (base/"v2_monitor/monitor.cpp").read_text(encoding="utf8")
        body = src.split("void tick()",1)[1].split("snprintf(line, sizeof(line),",1)[1]
        template,args = body.split("device, boot, app->version",1)
        fmt = "".join(json.loads(x.strip().rstrip(",")) for x in template.strip().splitlines())
        values = (["a"*12,"b"*16,"test","c"*16,1,1,31000000,-45,10,20] +
                  [10,20,5]*4 + [0,1,1,5,8,13,9900,3200,1000000,1,60,10,20,40,0,153600,1] + [0]*6 + [1,0,0])
        raw = (fmt.replace("%zu","%d").replace("%lld","%d") % tuple(values)).encode()
        self.assertLess(len(raw),int(re.search(r"char line\[(\d+)\]",src.split("void tick()",1)[1])[1]))
        self.assertIn("unsigned(radio.baseline)",args)
        self.assertEqual(self.store.accept(b"@P4JK "+raw)[1]["scene"],[1,1])
        values[23] = 2
        manager = (fmt.replace("%zu","%d").replace("%lld","%d") % tuple(values)).encode()
        self.assertEqual(self.store.accept(b"@P4JK "+manager)[1]["scene"],[2,1])
        header = (base/"v2_wifi/include/v2_wifi.hpp").read_text(encoding="utf8")
        self.assertIn("{ busy, cold, warm, connected }",header)

    def test_task_window(self):
        self.feed(range(1,36),mode=2)
        rec, = self.records()
        task = ["main",1,0,2,1000,4096,768,0,120,200,100,80,20,2]
        def put(us,total=1,flags=0):
            live.memory_details.accept(self.db,dict(v=1,type="tasks",device=rec["device"],
                boot=rec["boot"],us=us,total=total,offset=0,flags=flags,cost=1,
                workspace=1024,fail=[0,0,0],rows=[task]))
        put(rec["start_us"]-1)
        put(rec["end_us"]+1)
        put(rec["end_us"],2)
        put(rec["end_us"]-1,flags=2)
        self.assertIsNone(live.memory_details.baseline_tasks(self.db,rec))
        put(rec["start_us"])
        self.assertEqual(live.memory_details.baseline_tasks(self.db,rec)["main"][10],768)


class Live(unittest.TestCase):
    def test_legacy_probe_ignored(self):
        h = History(":memory:")
        self.addCleanup(h.db.close)
        store = live.Store(h)
        self.assertIsNone(store.accept(b'@P4JK {"type":"boot_cpu"}'))
        self.assertIsNone(h.db.execute("SELECT name FROM sqlite_master WHERE name='boot_cpu'").fetchone())

    def test_reset_history(self):
        h = History(":memory:")
        self.addCleanup(h.db.close)
        store = live.Store(h)
        store.save(sample(),[],None)
        self.assertEqual(h.db.execute("SELECT count(*) FROM faults").fetchone()[0],0)
        for code in (-1,256,True,None,"5"):
            with self.assertRaises(ValueError):
                store.save(dict(sample(),reset=code),[],None)
        for code in (1,3,5,6,9,255):
            for seq in (1,2):
                s = dict(sample(seq,boot=f"{code:016x}"),reset=code)
                live.Store(h).accept(b"@P4JK "+json.dumps(s).encode())
        rows = list(h.db.execute("SELECT reason,abnormal FROM faults ORDER BY rowid"))
        self.assertEqual([r[1] for r in rows],[0,0,1,1,1,1])
        self.assertEqual(rows[2][0],"中断看门狗 (5)")

    def test_panic_summary(self):
        h = History(":memory:")
        self.addCleanup(h.db.close)
        store = live.Store(h)
        panic = b"Guru Meditation Error: Core  1 panic'ed (Interrupt wdt timeout on CPU1)."
        for seq in (1,2):
            store.save(sample(seq),[],None)
        store.accept(b"\xff"+panic)
        store.accept(b"Core  0 register dump:")
        store.accept(b"MEPC : 0x00000000 RA : 0x00000000 SP : 0x00000000")
        store.accept(b"Core  1 register dump:")
        store.accept(b"MEPC : 0x4ff274d2 RA : 0x4ff274c0 SP : 0x4ff3f7e0")
        store.accept(panic)
        row, = h.db.execute("SELECT * FROM faults")
        self.assertEqual((row["reason"],row["core"]),("中断看门狗",1))
        self.assertIn("SP=0x4ff3f7e0",row["registers"])
        self.assertEqual(json.loads(row["snapshot"]),sample(2))
        store.accept(b"Rebooting...")
        store.accept(b"Guru Meditation Error: Core 0 panic'ed (private text).")
        self.assertIsNone(row["boot"])
        self.assertIsNone(row["device"])
        self.assertTrue(row["event_id"])
        orphan, = h.db.execute("SELECT * FROM faults WHERE snapshot IS NULL")
        self.assertIsNone(orphan["snapshot"])
        self.assertEqual(orphan["reason"],"程序异常")
        store.reset_capture()
        store.accept(b"MEPC : 0x00000000 RA : 0x00000000 SP : 0x00000000")
        self.assertIsNone(h.db.execute("SELECT registers FROM faults WHERE snapshot IS NULL").fetchone()[0])
        store.accept(b"abort() was called at PC 0x40012345 on core 0")
        abort = h.db.execute("SELECT core,reason FROM faults ORDER BY rowid DESC LIMIT 1").fetchone()
        self.assertEqual(tuple(abort),(0,"abort 0x40012345"))

    def test_map_panic_interrupted_frame(self):
        h = History(":memory:")
        self.addCleanup(h.db.close)
        store = live.Store(h)
        with self.assertRaises(ValueError):
            store.accept(b'@P4JK {"v":1,Guru Meditation Error: Core 0 panic\'ed (Load access fault)')
        store.accept(b"MEPC : 0x40001234 RA : 0x40012000 SP : 0x40010000")
        store.accept(b"MCAUSE : 0x00000005 MTVAL : 0x00000004")
        row, = h.db.execute("SELECT * FROM faults")
        self.assertIn("MEPC=0x40001234",row["registers"])
        self.assertIn("MTVAL=0x00000004",row["detail"])
        for line,reason in [(b"assert failed: fn /private/heap.c:42 (secret)", "断言失败 heap.c:42"),
                            (b"***ERROR*** A stack overflow in task map_decode has been detected.", "任务栈溢出 map_decode"),
                            (b"CORRUPT HEAP: secret","堆损坏"),
                            (b"Core 1 register dump:", "仅收到寄存器转储")]:
            store.reset_capture()
            store.accept(line)
            store.accept(b"Core 1 register dump:")
            store.accept(b"MEPC : 0x40001234 RA : 0x40012000 SP : 0x40010000")
            row = h.db.execute("SELECT * FROM faults ORDER BY rowid DESC LIMIT 1").fetchone()
            self.assertEqual(row["reason"],reason)
            self.assertIsNone(row["boot"])
            self.assertIn("MEPC=0x40001234",row["registers"])
        self.assertEqual(h.db.execute("SELECT count(*) FROM faults").fetchone()[0],5)

    def test_panic_boundaries(self):
        h = History(":memory:")
        self.addCleanup(h.db.close)
        store = live.Store(h)
        panic = b"Guru Meditation Error: Core 1 panic'ed (Interrupt wdt timeout on CPU1)."
        with patch("live.time.monotonic",return_value=100) as clock:
            for _ in range(2):
                store.accept(panic)
                store.accept(panic)
                store.accept(b"Rebooting...")
            store.save(sample(),[],None)
            clock.return_value = 104
            store.accept(panic)
            store.accept(panic)
            clock.return_value = 110
            store.accept(panic)
            store.save(sample(boot="a"*16),[],None)
            stage = dict(v=1,type="stage",device=sample()["device"],boot="b"*16,stage=0,
                         us=10,used=[1]*3,free=[1]*3,largest=[1]*3)
            store.accept(b"@P4JK "+json.dumps(stage).encode())
            store.accept(panic)
            store.accept(b"@P4JK "+json.dumps(stage).encode())
            store.accept(panic)
            store.reset_capture()
            store.accept(panic)
        rows = list(h.db.execute("SELECT event_id,boot,snapshot FROM faults"))
        self.assertEqual(len(rows),7)
        self.assertEqual(len({r[0] for r in rows}),7)
        self.assertTrue(all(r[0] and r[1] is None and r[2] is None for r in rows))

    def test_old_fault_table(self):
        h = History(":memory:")
        self.addCleanup(h.db.close)
        h.db.execute("""CREATE TABLE faults(device,boot,kind,received,firmware,image,reason,
                     abnormal,core,registers,snapshot,UNIQUE(device,boot,kind))""")
        with h.db:
            for _ in range(2):
                h.db.execute("INSERT INTO faults(kind,reason) VALUES('panic','old')")
        live.Store(h)
        store = live.Store(h)
        store.accept(b"abort() was called at PC 0x40012345 on core 0")
        self.assertEqual(tuple(h.db.execute("SELECT count(*),count(event_id) FROM faults").fetchone()),(3,1))

    def test_task_wdt_and_link(self):
        h = History(":memory:")
        self.addCleanup(h.db.close)
        store = live.Store(h)
        store.save(sample(1),[],None)
        line1 = b"E (1234) task_wdt: Task watchdog got triggered. The following tasks/users did not reset the watchdog in time:"
        with patch("live.time.monotonic",return_value=100) as clock:
            store.accept(line1)
            store.accept(b"E (1234) task_wdt:  - main (CPU 0)")
            store.accept(b"E (1234) task_wdt:  - idle1 (CPU 1)")
            clock.return_value = 110
            store.accept(line1)
        row, = h.db.execute("SELECT * FROM faults WHERE kind='wdt'")
        self.assertEqual(row["reason"],"任务看门狗告警")
        self.assertIn("main (CPU 0)",row["detail"])
        self.assertIn("idle1 (CPU 1)",row["detail"])
        self.assertEqual(json.loads(row["snapshot"]),sample(1))
        self.assertIsNone(row["core"])
        self.assertIsNone(row["boot"])
        store.save(dict(sample(2,boot="a"*16),reset=5),[],None)
        linked = h.db.execute("SELECT link_boot FROM faults WHERE kind='wdt'").fetchone()[0]
        self.assertEqual(linked,"a"*16)
        store.save(dict(sample(1,boot="b"*16),reset=1),[],None)
        self.assertEqual(h.db.execute("SELECT count(*) FROM faults WHERE link_boot IS NOT NULL").fetchone()[0],1)

    def test_panic_link_and_types(self):
        h = History(":memory:")
        self.addCleanup(h.db.close)
        store = live.Store(h)
        store.save(sample(1),[],None)
        with patch("live.time.monotonic",return_value=100):
            store.accept(b"Guru Meditation Error: Core  0 panic'ed (Unhandled debug exception).")
            store.accept(b"Rebooting...")
            store.accept(b"Guru Meditation Error: Core  0 panic'ed (Double exception).")
            store.accept(b"Rebooting...")
            store.accept(b"Guru Meditation Error: Core  0 panic'ed (Cache error).")
        rows = list(h.db.execute("SELECT reason FROM faults WHERE kind='panic' ORDER BY rowid"))
        self.assertEqual([r[0] for r in rows],["调试异常","CPU 锁死","缓存异常"])
        store.save(dict(sample(2,boot="c"*16),reset=4),[],None)
        link = h.db.execute("SELECT link_boot FROM faults WHERE reason='缓存异常'").fetchone()[0]
        self.assertEqual(link,"c"*16)
        self.assertEqual(h.db.execute("SELECT count(*) FROM faults WHERE link_boot IS NOT NULL").fetchone()[0],1)

    def test_factory_capacity_from_device(self):
        for mib in (4,10):
            total=mib*1024*1024
            rows=[measured(i,flash=[4118960,total,33554432]) for i in range(1,live.WINDOW+1)]
            metrics=live.resource_summary(rows)
            self.assertEqual(metrics["应用分区容量"],[total,"B"])
            self.assertAlmostEqual(metrics["应用分区占用"][0],100*4118960/total)

    def test_baseline_and_resume(self):
        history = History(":memory:")
        self.addCleanup(history.db.close)
        store = live.Store(history)
        for i in range(1,11):
            store.save(sample(i),[json.loads(line())],3)
        store.save(sample(1,"2"*16,"2"*16),[],3)
        versions = list(store.versions("000000000001"))
        self.assertEqual(len(versions),2)
        self.assertEqual(versions[0][4],[None]*6)
        self.assertEqual(versions[1][4],[23,42,10000,2000,3000,2000000])
        self.assertEqual(store.cursor("000000000001","0"*15+"1"),1)
        self.assertEqual(len(history.sessions()),1)
        self.assertEqual(history.sessions()[0]["total"],1)

    def test_records(self):
        h = History(":memory:")
        self.addCleanup(h.db.close)
        store = live.Store(h)
        self.assertIsNone(store.accept(b"ESP-IDF boot\n"))
        obj = sample()
        stage = dict(v=1,type="stage",device=obj["device"],boot=obj["boot"],stage=5,
                     us=123,used=[2,2,0],free=[8,6,16],largest=[5,5,16])
        for _ in range(2):
            store.accept(b"@P4JK "+json.dumps(stage).encode())
            store.accept(b"@P4JK "+line().encode())
            self.assertEqual(store.accept(b"@P4JK "+json.dumps(obj).encode()),("sample",obj))
        self.assertTrue(store.control(1,(obj["device"],obj["boot"])).endswith(b"000000011df\n"))
        for table in ("samples","operations","startup"):
            self.assertEqual(h.db.execute(f"SELECT count(*) FROM {table}").fetchone()[0],1)
        for invalid in (dict(stage,stage=100),dict(stage,extra="bad"),dict(obj,cpu=[9999,0])):
            with self.assertRaises(ValueError):
                store.accept(b"@P4JK "+json.dumps(invalid).encode())
        with self.assertRaises(ValueError):
            store.save(obj,[json.loads(line(boot="2"*16))],5)

    def test_heartbeat_and_durable_ack(self):
        h = History(":memory:")
        self.addCleanup(h.db.close)
        store = live.Store(h)
        s = sample()
        key = s["device"],s["boot"]
        self.assertEqual(store.control(1),b"@M11"+b"0"*27+b"\n")
        store.save(dict(s,cursor=44,monitor=[1,0,44]),[],None)
        self.assertEqual(store.control(2,key),b"@M12"+key[1].encode()+b"000000001ff\n")
        h.ingest([line(2)])
        self.assertTrue(store.control(1,key).endswith(b"000000001ff\n"))
        h.ingest([line(1)])
        self.assertTrue(store.control(1,key).endswith(b"000000021ff\n"))
        self.assertEqual(store.missing_events(key,6),4)
        h.ingest([line(7,lost=4)])
        self.assertTrue(store.control(1,key).endswith(b"000000071ff\n"))
        self.assertTrue(store.control(1,(key[0],"b"*16)).endswith(b"000000001ff\n"))
        self.assertEqual(len(store.control(0,key)),32)
        self.assertTrue(store.control(0,key).endswith(b"00000000000\n"))
        for bad in ([3,0,1],[1,4,1],[2,0,-1],[True,1,1],[]):
            with self.assertRaises(ValueError):
                live.check_sample(dict(s,monitor=bad))

    def test_serial_release(self):
        opened,closed = threading.Event(),threading.Event()
        sent = []
        detail = threading.Event()
        class Fake:
            def write(self,frame):
                sent.append(frame)
                if frame.startswith(b"@M12"):
                    detail.set()
                return len(frame)
            def __init__(self,**kw):
                assert kw["baudrate"] == 921600
                self.data = b"boot\r\n@P4JK "+json.dumps(sample()).encode()+b"\r\n"
                self.in_waiting = 33
            def open(self):
                assert not self.dtr and not self.rts and self.port == "COM6"
                opened.set()
            def read(self,n):
                time.sleep(.01)
                chunk,self.data = self.data[:n],self.data[n:]
                return chunk
            def close(self):
                closed.set()
        with tempfile.TemporaryDirectory() as folder, patch.object(live,"CACHE",Path(folder)), \
             patch.object(live.list_ports,"comports",return_value=[]), patch.object(live.serial,"Serial",Fake):
            client = live.Client(Path(folder)/"temp.db",History)
            with self.assertRaises(ValueError):
                client.start("192.168.1.225")
            client.start("com6")
            try:
                self.assertTrue(opened.wait(2))
                self.assertEqual(client.notifications.get(timeout=2),("address","COM6"))
                self.assertEqual(client.notifications.get(timeout=2)[0],"state")
                self.assertEqual(client.notifications.get(timeout=2)[0],"sample")
                self.assertTrue(sent[0].startswith(b"@M11"))
                client.details.set()
                self.assertTrue(detail.wait(2))
                opened.clear()
                with (Path(folder)/"flash-COM6.lock").open("a+b") as f:
                    f.seek(0)
                    live.msvcrt.locking(f.fileno(),live.msvcrt.LK_LOCK,1)
                    self.assertTrue(closed.wait(2))
                    self.assertTrue(sent[-1].startswith(b"@M10"))
                    f.seek(1)
                    live.msvcrt.locking(f.fileno(),live.msvcrt.LK_LOCK,1)
                    self.assertFalse(opened.is_set())
                self.assertTrue(opened.wait(3))
            finally:
                client.cancel.set()
                client.worker.join(3)
            self.assertFalse(client.worker.is_alive())
            h = History(client.path)
            try:
                self.assertEqual(h.db.execute("SELECT value FROM monitor_settings WHERE name='port'").fetchone()[0],"COM6")
            finally:
                h.db.close()

    def test_display(self):
        import dashboard
        a = dict(sample(),display=[1000000,20,60,40000,10000,6144000,0,153600,0])
        b = dict(sample(2),display=[2000000,10,120,50000,20000,3072000,1,153600,0])
        live.check_sample(a)
        self.assertEqual(live.display_summary([a,b]),(10,60,3,1,50,1,153600,0))
        self.assertEqual(dashboard.plot_values(a)[-2:],[20,60])
        self.assertIsNone(live.display_summary([a,sample()]))
        idle = dict(a,display=[1000000,0,-1,0,0,0,0,153600,1])
        self.assertEqual(live.display_summary([idle])[:5],(0,None,None,None,None))
        self.assertIn("PSRAM",dashboard.buffer_label(live.display_summary([idle])))
        for p in ([],[0]*9,[1,0,0,0,0,0,1,0,1]):
            with self.assertRaises(ValueError):
                live.check_sample(dict(a,display=p))
        h = History(":memory:")
        self.addCleanup(h.db.close)
        store = live.Store(h)
        for seq in range(1,11):
            store.save(dict(a,seq=seq),[],None)
        self.assertEqual(next(store.versions(a["device"],True))[5][:2],(20,60))

    def test_separate_boots(self):
        h = History(":memory:")
        self.addCleanup(h.db.close)
        store = live.Store(h)
        for boot in ("1"*16,"2"*16):
            for i in range(1,7):
                store.save(sample(i,boot=boot),[],None)
        row = next(store.versions(sample()["device"],True))
        self.assertEqual(row[3],6)
        self.assertIsNone(row[5])

    def test_split_layout(self):
        import tkinter as tk
        import operations
        root = tk.Tk()
        root.attributes("-alpha",0)
        self.addCleanup(root.destroy)
        h = History(":memory:")
        self.addCleanup(h.db.close)
        root.geometry("1280x860")
        live_area,log = operations.split_view(root,h.db)
        root.update()
        split = live_area.master
        self.assertAlmostEqual(live_area.winfo_height()/851,.65,places=2)
        split.sash_place(0,0,470)
        root.update()
        split.event_generate("<ButtonRelease-1>",x=300,y=472)
        root.update()
        split.destroy()
        root.geometry("1400x950")
        live_area,log = operations.split_view(root,h.db)
        root.update()
        self.assertAlmostEqual(live_area.winfo_height()/941,470/851,places=2)
        root.geometry("880x480")
        root.update()
        self.assertGreaterEqual(log.winfo_height(),218)

    def test_dashboard(self):
        import tkinter as tk
        from tkinter import ttk
        import dashboard
        root = tk.Tk()
        root.withdraw()
        self.addCleanup(root.destroy)
        history = History(":memory:")
        self.addCleanup(history.db.close)
        store = live.Store(history)
        obj = dict(sample(),display=[1000000,20,60,40000,10000,6144000,0,153600,0])
        store.save(obj,[],None)
        stage = dict(v=1,type="stage",device=obj["device"],boot=obj["boot"],stage=0,us=42,
                     used=[2,2,0],free=[8,6,16],largest=[5,5,16])
        store.accept(b"@P4JK "+json.dumps(stage).encode())
        active = []
        def fake_start(client,port):
            active.append(client)
            self.assertEqual(port,"COM6")
            client.send("sample",(obj,0))
            client.send("sample",(dict(obj,seq=2,uptime=obj["uptime"]+1000000),0))
        with patch.object(live.Client,"start",fake_start):
            dashboard.install(root,root,history,None,lambda *_:None)
        for timer in root.tk.call("after","info"):
            self.addCleanup(root.after_cancel,timer)
        errors = []
        root.report_callback_exception = lambda *args: errors.append(args)
        canvas = next(w for w in root.winfo_children()[1].winfo_children() if isinstance(w,tk.Canvas))
        lines = {canvas.itemcget(i,"fill") for i in canvas.find_all() if canvas.type(i)=="line"}
        self.assertTrue(set(dashboard.COLORS).issubset(lines))
        dashboard.plot(canvas,[obj,sample(2),dict(obj,seq=3,uptime=obj["uptime"]+2000000)])
        self.assertFalse(any(canvas.type(i)=="line" and canvas.itemcget(i,"fill")==dashboard.COLORS[-2]
                             for i in canvas.find_all()))
        head = root.winfo_children()[0]
        for button in head.winfo_children():
            if isinstance(button,ttk.Button) and button.cget("text") in ("版本对比","开机内存"):
                button.invoke()
        window = next(w for w in root.winfo_children() if isinstance(w,tk.Toplevel)
                      and w.title().startswith("版本对比"))
        bar = window.winfo_children()[0]
        def click(text):
            next(w for w in bar.winfo_children() if isinstance(w,ttk.Button)
                 and w.cget("text")==text).invoke()
        click("历史采样（含旧版）")
        for boot,img in (("a","1"),("b","2")):
            for i in range(1,36):
                store.save(measured(i,boot,img),[],None)
        click("刷新")
        baseline = next(w for f in window.winfo_children() for w in f.winfo_children()
                        if isinstance(w,ttk.Treeview))
        self.assertEqual(len(baseline.get_children()),2)
        baseline.selection_set(baseline.get_children())
        baseline.event_generate("<<TreeviewSelect>>")
        book = next(w for w in window.winfo_children() if isinstance(w,ttk.Notebook))
        metrics = next(w for f in book.winfo_children()[0].winfo_children()
                       for w in f.winfo_children() if isinstance(w,ttk.Treeview))
        self.assertEqual(metrics.item(metrics.get_children()[0],"values")[3],"+0.00 个百分点")
        baseline.selection_set(baseline.get_children()[-1])
        baseline.event_generate("<<TreeviewSelect>>")
        self.assertEqual(metrics.item(metrics.get_children()[0],"values")[1],"缺测")
        window.destroy()
        tables = [w for win in root.winfo_children() if isinstance(win,tk.Toplevel)
                  for w in win.winfo_children() if isinstance(w,ttk.Treeview)]
        self.assertEqual([len(t.get_children()) for t in tables],[1,1,1])
        store.save(dict(obj,seq=2,reset=1),[],None)
        store.accept(b"Guru Meditation Error: Core  1 panic'ed (Interrupt wdt timeout on CPU1).")
        next(w for w in head.winfo_children() if isinstance(w,ttk.Button)
             and w.cget("text")=="故障记录").invoke()
        faults = next(w for w in root.winfo_children() if isinstance(w,tk.Toplevel)
                      and w.title().startswith("故障记录"))
        table = next(w for w in faults.winfo_children() if isinstance(w,ttk.Treeview))
        self.assertEqual(len(table.get_children()),2)
        next(w for w in faults.winfo_children()[0].winfo_children()
             if isinstance(w,ttk.Checkbutton)).invoke()
        self.assertEqual(len(table.get_children()),1)
        self.assertIn("CPU1",table.item(table.focus(),"values"))
        self.assertIn("未知·有候选",table.item(table.focus(),"values"))
        faults.destroy()
        details = next(w for w in head.winfo_children() if isinstance(w,ttk.Button)
                       and w.cget("text")=="内存明细")
        with patch("static_memory.analyze",return_value=("test",{},[],{})):
            details.invoke()
            details.invoke()
        windows = [w for w in root.winfo_children() if isinstance(w,tk.Toplevel) and "内存明细" in w.title()]
        self.assertEqual(len(windows),2)
        windows[0].destroy()
        self.assertTrue(active[0].details.is_set())
        windows[1].destroy()
        self.assertFalse(active[0].details.is_set())
        self.assertFalse(errors,errors)

    def test_find_usb(self):
        from types import SimpleNamespace
        entry = SimpleNamespace(vid=1,pid=2,serial_number="mock",device="COM8")
        with patch.object(live.list_ports,"comports",return_value=[entry]):
            self.assertEqual(live.locate("COM6","1/2/mock"),"COM8")
            self.assertEqual(live.locate("COM6","1/2/unknown"),"COM6")

    def test_malformed(self):
        for bad in (dict(ram=[10,2,0]),dict(cpu=[1010,0]),dict(password="redacted"),dict(boot="x")):
            with self.assertRaises(ValueError):
                live.check_sample({**sample(),**bad})


class Losses(unittest.TestCase):
    def setUp(self):
        self.history = History(":memory:")
        self.db = self.history.db
        self.addCleanup(self.db.close)
        self.store = live.Store(self.history)

    def rows(self):
        return [tuple(r) for r in self.db.execute("SELECT kind,count,detail FROM losses ORDER BY kind")]

    def test_gap_counted(self):
        for i in (1,2,5):
            self.store.save(measured(i,boot="a"),[],None)
        self.assertEqual(self.rows(),[("gap",2,"累计 2 条 · 最近序号 3～4 共 2 条")])

    def test_gap_same_boot_only(self):
        self.store.save(measured(1,boot="a"),[],None)
        self.store.save(measured(9,boot="b"),[],None)
        self.assertEqual(self.rows(),[])

    def test_gap_accumulates(self):
        for i in (1,3,6):
            self.store.save(measured(i,boot="a"),[],None)
        kind,count,detail = self.rows()[0]
        self.assertEqual((kind,count),("gap",3))
        self.assertEqual(detail,"累计 3 条 · 最近序号 4～5 共 2 条")

    def test_loss_classes(self):
        self.store.loss_identity = ("000000000001","a"*16)
        self.store.loss("invalid","无法解析的记录行")
        self.store.loss("invalid","无法解析的记录行")
        self.store.loss("overflow","缓冲超过 2048 字节，已丢弃")
        self.store.loss("bogus","忽略")
        self.assertEqual([(k,c) for k,c,_ in self.rows()],[("invalid",2),("overflow",1)])

    def test_loss_without_session(self):
        self.store.loss("invalid","无法解析的记录行")
        self.assertEqual(self.rows(),[])

    def test_gap_sets_session(self):
        self.store.save(measured(1,boot="a"),[],None)
        self.assertEqual(self.store.loss_identity,("000000000001","a"*16))
        self.store.loss("overflow","缓冲超过 2048 字节，已丢弃")
        self.assertEqual(self.rows(),[("overflow",1,"缓冲超过 2048 字节，已丢弃")])

if __name__=="__main__":
    unittest.main()
