"""No device access. Exercise the COM record path, rendering and optional local artifacts."""
import hashlib
import json
import unittest
from unittest.mock import patch
from check_live import History, live, sample
import memory_details as md
import static_memory as sm


class Details(unittest.TestCase):
    def setUp(self):
        self.store = live.Store(History(":memory:"))
        self.db = self.store.db
        self.addCleanup(self.db.close)
        s = sample()
        self.key = s["device"],s["boot"]
        self.send(s)
        self.row = ["main",1,0,2,2**32-50,4096,256,0,120,200,100,80,20,2]
        self.packet = dict(v=1,type="tasks",device=self.key[0],boot=self.key[1],us=1000,
                           total=1,offset=0,flags=0,cost=20,workspace=36900,fail=[0,0,0],rows=[self.row])

    def send(self,obj):
        self.store.accept(b"@P4JK "+json.dumps(obj).encode())

    def test_batches(self):
        self.assertEqual(md.batches(self.db,self.key),([], ""))
        self.send(self.packet)
        self.send(self.packet)
        new = dict(self.packet,us=2000,total=2)
        self.send(dict(new,offset=1,rows=[["idle",2,*self.row[2:]]]))
        snaps,msg = md.batches(self.db,self.key)
        self.assertIn("1/2",msg)
        self.assertEqual(snaps[0]["us"],1000)
        self.row[4],self.row[8] = 50,130
        self.send(new)
        snaps,msg = md.batches(self.db,self.key)
        self.assertFalse(msg)
        first,second = md.ranked(snaps)
        self.assertEqual((first[0],first[8],first[12]),("main",10,10.0))
        self.assertIsNone(second[12])

    def test_invalid(self):
        self.send(self.packet)
        for bad in (dict(extra=1),dict(rows=[]),dict(rows=[["bad name",*self.row[1:]]]),
                    dict(flags=3),dict(offset=1),dict(total=49),dict(fail=[True,1,0])):
            with self.assertRaises(ValueError):
                self.send(dict(self.packet,**bad))

    def test_alloc_fault(self):
        self.send(self.packet)
        self.assertFalse(self.db.execute("SELECT 1 FROM faults WHERE kind='alloc'").fetchone())
        self.send(dict(self.packet,us=2000,fail=[1,64,0x20]))
        row, = self.db.execute("SELECT device,boot,reason,detail,abnormal FROM faults WHERE kind='alloc'")
        self.assertEqual((row["device"],row["boot"],row["abnormal"]),(self.key[0],self.key[1],1))
        self.assertIn("1 次",row["reason"])
        self.assertIn("64 B",row["detail"])
        self.send(dict(self.packet,us=3000,fail=[1,64,0x20]))
        self.assertEqual(self.db.execute("SELECT count(*) FROM faults WHERE kind='alloc'").fetchone()[0],1)
        self.send(dict(self.packet,us=4000,fail=[2,128,0x8]))
        row, = self.db.execute("SELECT reason,detail FROM faults WHERE kind='alloc'")
        self.assertIn("2 次",row["reason"])
        self.assertIn("128 B",row["detail"])

    def test_alloc_invalid(self):
        self.send(self.packet)
        self.send(dict(self.packet,us=2000,fail=[0,0,0]))
        self.assertFalse(self.db.execute("SELECT 1 FROM faults WHERE kind='alloc'").fetchone())

    def test_blocks(self):
        self.assertFalse(md.block_rows(self.db,self.key)[1])
        pkt = dict(v=1,type="blocks",device=self.key[0],boot=self.key[1],us=1000,
                   total=61,offset=60,data="800000001000")
        self.send(pkt)
        self.send(pkt)
        self.assertFalse(md.block_rows(self.db,self.key)[1])
        self.send(dict(pkt,offset=0,data="003f00000010"*60))
        self.assertFalse(md.block_rows(self.db,self.key)[1])
        self.send(self.packet)
        note,rows = md.block_rows(self.db,self.key)
        self.assertIn("61",note)
        self.assertEqual(rows[0],("main #1","PSRAM","任务栈 · main #1",4096,1,4096))
        self.assertEqual(rows[1][-3:],(16,60,960))
        for bad in (dict(extra=0),dict(offset=20),dict(data="ff"*6),dict(data="80"*6),
                    dict(data="a"),dict(data="803f00000100"),dict(total=62)):
            with self.assertRaises(ValueError):
                self.send(dict(pkt,**bad))

    def test_timing(self):
        old = sample()
        self.assertEqual(list(md.timing_rows([old])),[])
        new = dict(sample(2),display=[1000000,1,60,4000,3000,123,0,153600,1],
                   timing=[60,15000,30,7000,4,52000])
        self.send(new)
        self.assertEqual(next(md.timing_rows([new]))[2:],(60,15,30,7,1,4,3,4,52))
        for bad in ([],[0]*7,[0]*5+[-1],[0]*5+[True]):
            with self.assertRaises(ValueError):
                self.send(dict(new,timing=bad))

    def test_trend(self):
        samples = [dict(sample(i),ram=[100*i,10000,0]) for i in range(60,0,-1)]
        self.assertIn("持续增长",md.growth(samples))
        samples[4]["seq"] = 0
        self.assertIn("待采集",md.growth(samples))

    def test_local_map(self):
        path = sm.ROOT/".cache/build/p4jk_v2.elf"
        if not path.exists() or not path.with_suffix(".map").exists():
            self.skipTest("no local ELF/map")
        with path.open("rb") as f:
            image = hashlib.file_digest(f,"sha256").hexdigest()[:16]
        _,regions,objects,totals = sm.analyze(image)
        self.assertTrue(objects and totals)
        for kind in ("RAM","PSRAM","Flash","其他"):
            self.assertEqual(sum(n for _,_,n,k in regions.values() if k==kind),
                             sum(n for (_,_,k),n in totals.items() if k==kind))
            self.assertGreaterEqual(totals["未归属及对齐","",kind],0)

    def test_window(self):
        import tkinter as tk
        root = tk.Tk()
        root.withdraw()
        try:
            self.send(self.packet)
            with patch.object(sm,"analyze",return_value=("测试",{},[],{})):
                win = md.open_window(root,self.db,lambda:self.key,live.STAGES,None,None)
                win.withdraw()
                root.update()
                book = next(w for w in win.winfo_children() if w.winfo_class()=="TNotebook")
                self.assertEqual(len(book.tabs()),8)
                self.assertIn("WiFi 回收验收",[book.tab(tab,"text") for tab in book.tabs()])
        finally:
            root.destroy()


if __name__=="__main__":
    unittest.main()
