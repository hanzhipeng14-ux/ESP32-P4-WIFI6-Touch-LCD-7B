"""Offline checks: no serial access, network, build or on-disk device history."""
import json
from pathlib import Path
import re
import sys
import unittest

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / "monitor"))
from operations import History, result_label, FIELDS

components = root / "firmware/components"


def line(seq=1, **changes):
    row = dict(v=1, device="000000000001", boot="0000000000000001", firmware="test",
               seq=seq, lost=0, id=seq, parent=0, app="wifi", module="ui", action="input",
               start=seq*10, end=seq*10+5, result=0, ram=42, dma=8, psram=-4, remaining=-1)
    row.update(changes)
    return json.dumps(row)


class Operations(unittest.TestCase):
    def setUp(self):
        self.h = History(":memory:")
        self.addCleanup(self.h.db.close)

    def test_track_summary(self):
        data=[line(i,app="track",action=key,remaining=n,result=code) for i,(key,n,code) in enumerate([
            ("trk_pending",9,0),("trk_checked",320,0),("trk_missing",2,0),
            ("trk_post",16,0),("trk_retry",5,401),("trk_repair",2,0),("trk_sync",320,0)],1)]
        self.h.ingest(data)
        s=self.h.sessions()[0]
        self.assertIn("内存待发 9 点",self.h.track_summary(s))
        self.assertIn("已知待补 2 点",self.h.track_summary(s))
        self.assertEqual([r["action"] for r in self.h.events(s,failed=True)],["trk_retry"])
        self.assertIn("HTTP 401",result_label(json.loads(data[4])))
        self.assertEqual(result_label(json.loads(data[3])),"16 点")

    def test_road(self):
        import road_log as log
        import contextlib, io
        def make(i):
            data=log.ROW.pack(i,*([0]*19),1,0,0)
            return data[:60]+log.checksum(data[:60]).to_bytes(4,"little")
        self.assertEqual(log.ROW.size,64)
        self.assertEqual(len(next(log.records(make(1)))),len(log.FIELDS))
        with contextlib.redirect_stderr(io.StringIO()):
            rows=list(log.records(make(1)+bytes(64)+make(2)+b"x"))
        self.assertEqual([int(r[0],16) for r in rows],[1,2])
        ring=make(1)+make(2)*(log.LIMIT//64-1)+(64).to_bytes(4,"little")
        self.assertEqual(int(next(log.records(ring))[0],16),2)
        self.assertEqual(result_label(json.loads(line(action="road_cpu",remaining=951*1002+201))),"95.0% / 20.0%")

    def test_wifi_phases(self):
        self.h.ingest([line(i, module="radio", action=a, remaining=n, result=r, end=i*10)
                       for i,(a,n,r) in enumerate([("sta_start",-1,0),("sta_leave",201,0),
                           ("sta_no_ap",0,12289),("sta_leave",254,0),("phase_lost",2,-1)],1)])
        session=self.h.sessions()[0]
        rows=list(self.h.events(session))
        self.assertEqual([result_label(r) for r in rows[1:]],
                         ["201 未找到热点","错误 12289 · 无原因码","254 未知原因","丢失 2 条"])
        self.assertEqual([r["seq"] for r in self.h.events(session,failed=True)],[3,5])

    def test_https_pool(self):
        for code, text in [(1,"1/3 空闲"),(7,"3/3 下载中"),(8,"0/3 建立连接"),
                           (12,"0/3 离线"),(16,"0/3 等待校时"),(20,"0/3 等待重连"),
                           (24,"0/3 内存受限"),(28,"0/3 已释放")]:
            row=json.loads(line(action="net_pool",remaining=code))
            self.assertEqual(result_label(row),"HTTPS "+text)

    def test_newest_first_and_replay(self):
        self.h.ingest([line(3,start=20,result=1),line(1,result=1),line(2)])
        session = self.h.sessions()[0]
        def ids(**options):
            return [r["seq"] for r in self.h.events(session, **options)]
        self.assertEqual(ids(newest=True), [3,2,1])
        self.assertEqual(ids(newest=True,failed=True), [3,1])
        self.assertEqual(ids(), [1,2,3])
        self.h.ingest([line(i) for i in range(4,205)])
        self.assertEqual(ids(newest=True,recent=True), list(range(204,4,-1)))

    def test_map_https_diagnostics(self):
        from operations import NAMES
        cases = [("net_connect",0x7002,"连接失败"), ("net_errno",118,"errno 118"),
                 ("net_transport",0x8001,"DNS"), ("net_transport",0x8004,"TCP"),
                 ("net_transport",0x801A,"TLS 握手"), ("net_tls",-0x2700,"-0x2700"),
                 ("net_cert",0x208,"不受信任、尚未生效"), ("net_ram_block",-1,"可用 0 B"),
                 ("net_dma",-32769,"32,768 B"), ("net_status",0x50000+403,"HTTP 403"),
                 ("net_retry1",0,"成功")]
        rows = [line(i,app="map",module="https",parent=50,action=a,result=r)
                for i,(a,r,_) in enumerate(cases,1)]
        self.assertEqual(self.h.ingest(rows),len(cases))
        events = list(self.h.events(self.h.sessions()[0],app="map",module="https"))
        self.assertEqual(len(events),len(cases))
        for row,(action,_,expected) in zip(events,cases):
            self.assertIn(action,NAMES)
            self.assertEqual(row["parent"],50)
            self.assertIn(expected,result_label(row))

    def test_download_lane_bytes(self):
        self.h.ingest([line(i, app="map", module="download",action=f"net_lane{i}",
                            remaining=1024 if i<3 else -1,result=0 if i<3 else 263,
                            start=i*1000000,end=(i+1)*1000000) for i in range(1,4)])
        session=self.h.sessions()[0]
        self.assertIn("1.0 KiB/s", result_label(next(self.h.events(session))))
        self.assertEqual([r["seq"] for r in self.h.events(session,failed=True)],[3])

    def test_map_memory(self):
        self.h.ingest([line(i,app="map",module="resources",action=action,remaining=n,result=e)
                       for i,(action,n,e) in enumerate([("map_peak",3932160,0),
                           ("map_left",0,0),("map_left",196608,259)],1)])
        session=self.h.sessions()[0]
        self.assertEqual([result_label(r) for r in self.h.events(session)],
                         ["3,932,160 B","0 B","196,608 B"])
        self.assertEqual([r["seq"] for r in self.h.events(session,failed=True)],[3])

    def test_label_pixels(self):
        self.h.ingest([line(i,app="map",module="render",action="cva_blend",remaining=n)
                       for i,n in enumerate((-1,0,10368),1)])
        session=self.h.sessions()[0]
        self.assertEqual([result_label(r) for r in self.h.events(session)],
                         ["旧版未统计","无可见变化","改变 10,368 像素"])
        self.assertFalse(list(self.h.events(session,failed=True)))

    def test_tf_metrics(self):
        from map_compare import summarize
        db=self.h.db
        db.execute("CREATE TABLE samples(boot TEXT,uptime INTEGER,seq INTEGER,payload TEXT)")
        boot="0000000000000001"
        db.execute("INSERT INTO samples VALUES(?,1,1,?)",
                   (boot,json.dumps(dict(firmware="test",image="abc",uptime=1))))
        events=[("map_l1",8),("map_needed",16),("map_tf_read",0),("map_tf_read",4096),
                ("map_tf_batch",65536),("map_tf_sync",-1),("map_tf_khz",40000),
                ("map_tf_queue",4000000),("map_l2_hit",512),("map_tf_count",32)]
        self.h.ingest([line(i,app="map",module="storage",action=a,remaining=n,start=i*10000,end=i*10000+2000)
                       for i,(a,n) in enumerate(events,1)])
        session=self.h.sessions()[0]
        self.assertFalse(list(self.h.events(session,failed=True)))
        text=" ".join(summarize(db,boot))
        for expected in ("8/16","1/3","1/2","40 MHz","4000000 B","P95 2.00 ms","32000.0 KiB/s"):
            self.assertIn(expected,text)
        self.h.ingest([line(11,app="map",module="storage",action="map_tf_read",result=264,remaining=0)])
        self.assertEqual(len(list(self.h.events(session,failed=True))),1)

    def test_map_prefetch_report(self):
        from map_compare import summarize
        db = self.h.db
        db.execute("CREATE TABLE samples(boot TEXT,uptime INTEGER,seq INTEGER,payload TEXT)")
        boot = "0000000000000001"
        db.execute("INSERT INTO samples VALUES(?,1,1,?)",
                   (boot,json.dumps(dict(firmware="test",image="abc",uptime=1))))
        actions = ["map_early_pan","map_ahead_put","map_ahead_hit","map_ahead_put",
                   "map_load_img","map_jpeg","net_handshake","net_send","net_wait_headers"]
        self.h.ingest([line(i,app="map",module="cache",action=a)
                       for i,a in enumerate(actions,1)])
        report = " ".join(summarize(db,boot))
        self.assertIn("1/2 (50.0%)",report)
        for name in actions[4:]:
            self.assertIn(name,report)

    def test_map_config_stack_boundary(self):
        source=(components/"v2_map_config/config.cpp").read_text("utf8")
        ui=(components/"v2_settings/map_page.inc").read_text("utf8")
        app=(components/"v2_map_app/app.cpp").read_text("utf8")
        for page in (ui,app):
            self.assertNotRegex(page,r"\b(?:nvs_\w+|course_up|maps::load)\s*\(")
            self.assertIn(".config.poll(",page)
        for fn in ("read_key","read_course"):
            body=source.split("static esp_err_t "+fn+"(",1)[1].split("\n}",1)[0]
            self.assertLess(body.index("esp_ptr_internal"),body.index("nvs_open"))
        self.assertIn('xTaskCreatePinnedToCore(read_info,"cfg_read",4096,nullptr',source)
        worker=source.split("static void read_info(",1)[1].split("\n}",1)[0]
        self.assertIn("volatile char &ch:key",worker)
        self.assertIn("vTaskDelete(nullptr)",worker)
        self.assertNotIn("lv_obj",worker)

    def test_map_layers(self):
        from operations import NAMES
        events = [("gps","map_position",261), ("download","vec_get",0),
                  ("download","cva_get",0x50000+403), ("decode","vec_png",264),
                  ("config","map_key_read",0x1102), ("cache","map_free",0)]
        self.h.ingest([line(i,app="map",module=m,action=a,result=r)
                       for i,(m,a,r) in enumerate(events,1)])
        session = self.h.sessions()[0]
        self.assertEqual([result_label(r) for r in self.h.events(session,app="map",failed=True)],
                         ["无定位，使用示例中心","HTTP 403","响应或图片无效","尚未设置 Key"])
        self.assertEqual([r["action"] for r in self.h.events(session,module="download",failed=True)],["cva_get"])
        sources = list(components.glob("v2_map_*/*.cpp"))+[components/"v2_settings/map_page.inc", components/"v2_map_app/navigation.hpp"]
        for source in sources:
            for tag in re.findall(r'"((?:map_|vec_|cva_|net_)[a-z0-9_]+)"',source.read_text(encoding="utf8")):
                if tag not in {"map_key"}:
                    self.assertIn(tag,NAMES)

    def test_batch_failure_retry(self):
        actions = [("cleanup_failed",3,1), ("close_audit",3,1), ("close",4,-1),
                   ("end_instance",6,-1), ("batch_complete",6,-1), ("end_all",0,-1),
                   ("close_audit",8,0), ("close",9,-1), ("retry_cleanup",11,-1),
                   ("batch_complete",11,-1), ("retry_all",0,-1)]
        rows = [line(i, action=a, parent=p, remaining=r, result=-1 if i<=6 else 0,
                     app="system" if i in (5,6,10,11) else "test1",
                     module="resources" if r>=0 else "manager")
                for i,(a,p,r) in enumerate(actions,1)]
        self.assertEqual(self.h.ingest(rows),11)
        session = self.h.sessions()[0]
        events = list(self.h.events(session))
        self.assertEqual([e["parent"] for e in events],[a[1] for a in actions])
        self.assertEqual([e["remaining"] for e in events if e["action"]=="close_audit"],[1,0])
        self.assertEqual(session["missing"],0)

    def test_gap_backfill_replay(self):
        self.assertEqual(self.h.ingest([line(),line(3,lost=1)]), 2)
        self.assertEqual(self.h.sessions()[0]["missing"], 1)
        self.assertEqual(self.h.ingest([line(2),line(3)]), 1)
        session = self.h.sessions()[0]
        self.assertEqual(session["missing"], 0)
        self.assertEqual([r["seq"] for r in self.h.events(session)], [1,2,3])

    def test_filter_and_audit(self):
        self.h.ingest([line(), line(2, action="close_audit", module="resources", remaining=1),
                       line(3, action="close_audit", remaining=0),
                       line(4, action="connect", result=263, parent=1)])
        session = self.h.sessions()[0]
        self.assertEqual(len(list(self.h.events(session,failed=True))),2)
        audit = list(self.h.events(session,"wifi","resources","close_audit"))
        self.assertEqual(len(audit),1)
        self.assertIn("残留",result_label(audit[0]))
        self.assertEqual(list(self.h.events(session,app="other")), [])

    def test_reboot_and_conflict(self):
        self.h.ingest([line(), line(boot="0000000000000002"), line(device="000000000002")])
        self.assertEqual(len(self.h.sessions()),3)
        with self.assertRaises(ValueError):
            self.h.ingest([line(result=-1)])

    def test_test_app_replay(self):
        actions = ["app_start","test_alloc","increment","app_suspend","app_resume","close","close_audit"]
        self.h.ingest([line(i,app="test1",action=action,remaining=0 if action=="close_audit" else -1,
                            parent=6 if i==7 else 0) for i,action in enumerate(actions,1)])
        session = self.h.sessions()[0]
        events = list(self.h.events(session,app="test1"))
        self.assertEqual([e["action"] for e in events],actions)
        self.assertEqual(events[-1]["parent"],events[-2]["id"])
        self.assertEqual(list(self.h.events(session,failed=True)),[])

    def test_atomic_rejection(self):
        for bad in (line(2,password="redacted"),line(2,end=1),line(2,v=2),
                    line(2,action="close_audit"),line(2,id=True),"bad"):
            with self.assertRaises(ValueError):
                self.h.ingest([line(),bad])
            self.assertFalse(self.h.sessions())

    def test_protocol_and_privacy(self):
        source = (components / "v2_trace/trace.cpp").read_text("utf-8")
        self.assertEqual(re.findall(r'"(\w+)":',source), FIELDS)
        page = (components / "v2_hardware/wifi_page.cpp").read_text("utf-8")
        actions = re.findall(r'"(\w+)"', page.split("actions[] = {")[1].split("};")[0])
        keys = re.findall(r'"(\w+)"', page.split("map[] = {")[1].split("};")[0])
        self.assertEqual(len(keys), len(actions))
        self.assertEqual([event for k,event in zip(keys,actions) if k.isdigit()], ["input"]*10)
        self.assertIn("trace::release_all", page)
        diagnostics = (components / "v2_hardware/diagnostics.cpp").read_text("utf-8")
        for token in ("Touch test","lv_indev_get_point","touch_text","show_touch","touch.presses"):
            self.assertNotIn(token,diagnostics)
        self.assertIn("esp_lcd_touch_get_data",diagnostics)
        self.assertIn("record_touch",diagnostics)
        self.assertIn("wifi::acquire(settings)",page)
        self.assertIn("wifi::release(settings)",page)
        self.assertIn("wifi::set_manual(enable)",diagnostics)


if __name__ == "__main__":
    unittest.main()
