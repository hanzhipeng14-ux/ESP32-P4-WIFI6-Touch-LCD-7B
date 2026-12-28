"""Offline replay with the actual monitor schema and sample collector."""
import unittest
from unittest.mock import patch
from check_live import History, live, measured
from recovery import classify, report, trend


class Recovery(unittest.TestCase):
    def setUp(self):
        self.store = live.Store(History(":memory:"))
        self.db = self.store.db
        self.addCleanup(self.db.close)
        s = measured(1)
        self.key = s["device"], s["boot"]
        self.image = s["image"]
        self.send(1, 35, radio=1, ram=9000)

    def send(self, start, n, radio=2, ram=10000, mode=1, ps=3000):
        for i in range(start, start+n):
            self.store.save(measured(i,radio=radio,mode=mode,ram=[ram,20000,9000],
                                     psram=[ps,10000,6000]), [], 0)

    def op(self, seq, action="power_down", remaining=-1, parent=0):
        us = measured(seq)["uptime"]
        self.db.execute("""INSERT INTO operations(device,boot,app,seq,id,parent,action,start,end,result,remaining)
                        VALUES(?,?,'wifi',?,?,?,?,?,?,0,?)""",
                        (*self.key,seq,seq,parent,action,us-100,us,remaining))

    def rows(self):
        return report(self.db,self.key,self.image)

    def test_window(self):
        self.op(35,"manual_on")
        self.op(36)
        self.send(36,1,ps=3200)
        self.send(37,28)
        self.assertEqual(self.rows()[0][3], "数据不足")
        self.send(65,1)
        self.assertTrue(all(r[8] is None and r[3]=="数据不足" for r in self.rows()))
        self.send(66,5)
        rows = {r[2]:r for r in self.rows()}
        self.assertIn("需切明细模式",rows["RAM"][5])
        self.assertEqual(rows["RAM"][9:12],(0,0,1000))
        self.assertEqual(rows["PSRAM"][13],"延迟释放 200")
        self.db.execute("UPDATE baselines SET image='different'")
        self.assertTrue(all(r[8] is None and r[3]=="数据不足" for r in self.rows()))

    def test_interruption(self):
        self.op(35,"manual_on")
        self.op(36)
        self.send(36,20)
        self.send(57,10)
        self.send(67,20,mode=2)
        self.assertEqual(len(self.rows()),1)
        self.send(87,10,mode=2)
        self.assertIn("缺完整快照",self.rows()[0][5])

    def test_three_cycles(self):
        for i in range(3):
            start = 36+i*40
            self.op(start-1,"manual_on")
            self.op(start,"open")
            self.op(start+1,"close_audit",0,start+2)
            self.op(start+2,"close")
            self.op(start+3)
            self.send(start+3,35,ram=10000+i)
        rows = self.rows()
        self.assertEqual(len(rows),9)
        self.assertIn(("RAM","异常","疑似泄漏"),[r[2:5] for r in rows[:3]])
        self.assertEqual(rows[0][6],0)

    def test_new_session_separates_power_down_from_page_close(self):
        self.op(36,"close")
        self.op(37,"manual_on")
        self.op(38,"power_down")
        self.assertEqual([r[0] for r in self.rows()],["38","36"])

    def test_limits(self):
        for pool in ("ram","dma"):
            self.assertEqual(trend([1,2,3],pool),"疑似泄漏")
        for values in ([0,180,0],[1,181,513],[1,600,600]):
            self.assertEqual(trend(values,"psram"),"波动")
        self.assertEqual(trend([1,181,514],"psram"),"疑似泄漏")
        self.assertIn("数据不足",trend([1,900],"psram"))


    def test_audit_and_task_evidence(self):
        for i in range(3):
            start = 36+i*40
            self.op(start-1,"init")
            self.op(start,"open")
            self.op(start+1,"close_audit",0,start+2)
            self.op(start+2,"close")
            self.op(start+3)
            self.send(start+3,35,mode=2)
        with patch("recovery.baseline_tasks",return_value={"main": ()}):
            self.assertTrue(all(r[3]=="通过" for r in self.rows()[:3]))
            self.db.execute("UPDATE operations SET remaining=1 WHERE seq=117")
            self.assertTrue(all(r[3]=="异常" for r in self.rows()[:3]))
            self.db.execute("DELETE FROM operations WHERE seq=117")
            self.assertTrue(all(r[3]=="数据不足" for r in self.rows()[:3]))
        with patch("recovery.baseline_tasks",return_value={"v2_wifi": ()}):
            self.assertTrue(all(r[3]=="异常" for r in self.rows()[:3]))

    def test_missing_audit_then_double_open(self):
        for i in range(4):
            start = 36+i*50
            self.op(start,"manual_on")
            for page in range(2 if i == 3 else 1):
                pos = start+1+page*3
                self.op(pos,"open")
                if i:
                    self.op(pos+1,"close_audit",0,pos+2)
                self.op(pos+2,"close")
            self.op(start+7)
            self.send(start+7,35,ps=3000+300*i,mode=2)
        rows = [r for r in self.rows() if r[2]=="PSRAM"]
        self.assertEqual(len(rows),4)
        self.assertEqual(rows[0][4],"疑似泄漏")
        self.assertTrue(all(r[4].startswith("数据不足") for r in rows[1:]))
        self.db.execute("UPDATE operations SET remaining=2 WHERE seq=188")
        self.assertEqual(self.rows()[0][6],2)
        self.db.execute("DELETE FROM operations WHERE seq=188")
        self.assertEqual(self.rows()[0][3],"数据不足")

    def test_buffer_evidence(self):
        initial = [68,516,1028]
        series = [(0,1000,initial),(1,1048,initial),(2,2060,[68,1028,1540])]
        change,note = classify(series,"psram")
        self.assertEqual(change,"疑似驱动缓存增长")
        self.assertIn("+36 B",note)
        for sizes in (None,initial,[68,516,1028,1024],[68,1029,1540]):
            self.assertEqual(classify(series[:2]+[(2,2060,sizes)],"psram")[0],"疑似泄漏")
        self.assertEqual(classify(series[:2]+[(2,2537,series[-1][2])],"psram")[0],"疑似泄漏")


if __name__ == "__main__":
    unittest.main()
