import unittest
from datetime import datetime

from p4_monitor_core import (
    MonitorModel,
    SerialLineFramer,
    classify_line,
    used_percent,
)


class MonitorModelTests(unittest.TestCase):
    def test_parses_memory_percent_and_stack(self):
        model = MonitorModel()
        model.ingest(
            "I (1) Main: [main.cpp:0102](log_heap_caps_snapshot): "
            "[MEM][periodic] INTERNAL bytes free=133055 min=132384 largest=88064 total=502375"
        )
        model.ingest("[P4-MEM][stack] cruise_io_free=9400 bytes map_http_used=12")
        self.assertAlmostEqual(
            used_percent(model.pools["INTERNAL"]),
            73.5148,
            places=2,
        )
        self.assertEqual(model.stacks["cruise_io"], 9400)
        self.assertEqual(model.map_http_used, 12)

    def test_parses_cruise_cache_and_mem_info_stack(self):
        model = MonitorModel()
        model.ingest("[main.cpp] [MEM][periodic] INTERNAL bytes free=300 min=250 largest=200 total=1000")
        model.ingest("[main.cpp] [MEM][periodic] DMA bytes free=100 min=90 largest=80 total=500")
        model.ingest("[main.cpp] [MEM][periodic] PSRAM bytes free=1000 min=900 largest=800 total=2000")
        model.ingest("[main.cpp] [MEM][periodic] mem_info_stack_free=2108 bytes")
        model.ingest(
            "[P4-MEM][Cruise] tiles=32/32 tile_bytes=4194304 pending=0 pending_bytes=0 "
            "cache=1 hold=0 blocked=0 guard=0 psram_free=11260060 largest=11010048"
        )
        self.assertEqual(model.mem_info_stack_free, 2108)
        self.assertEqual(model.cruise["tiles"], "32/32")
        self.assertEqual(model.cruise["tile_bytes"], 4194304)
        self.assertEqual(len(model.history), 1)
        self.assertEqual(model.history[0][1]["DMA"], 100)

    def test_history_and_events_are_bounded(self):
        model = MonitorModel(history_limit=2, event_limit=3)
        for index in range(4):
            timestamp = datetime(2026, 12, 23, 0, 0, index)
            model.ingest(
                "[MEM][periodic] PSRAM bytes free={} min=1 largest=1 total=100".format(index),
                received_at=timestamp,
            )
        self.assertEqual(len(model.history), 2)
        self.assertEqual(len(model.events), 3)

    def test_classifies_reboot_and_memory_errors(self):
        self.assertEqual(classify_line("Guru Meditation Error: Core 0 panic"), "错误")
        self.assertEqual(classify_line("Brownout detector was triggered"), "错误")
        self.assertEqual(classify_line("E (10) heap_caps_malloc failed"), "错误")
        self.assertEqual(classify_line("W (10) retry connection"), "警告")

    def test_framer_combines_partial_chunks(self):
        framer = SerialLineFramer(max_line_bytes=64)
        first = framer.feed(b"[MEM][periodic] INTERNAL bytes free")
        self.assertEqual(first, [])
        second = framer.feed(b"=123 total=500\r\nnext")
        self.assertEqual(second[0][0], "line")
        self.assertIn("free=123", second[0][1])
        self.assertEqual(framer.feed(b""), [])

    def test_framer_rejects_overlong_line_until_newline(self):
        framer = SerialLineFramer(max_line_bytes=8)
        records = framer.feed(b"0123456789")
        self.assertIn(("overlong", 8), records)
        records = framer.feed(b"tail")
        self.assertEqual(records, [])
        records = framer.feed(b"\n")
        self.assertEqual(records, [])

    def test_reboot_and_disconnect_expire_current_memory(self):
        model = MonitorModel()
        model.start_connection()
        model.ingest(
            "[MEM][periodic] INTERNAL bytes free=300 min=250 largest=200 total=1000"
        )
        model.ingest("[P4-MEM][stack] cruise_io_free=9400 bytes")
        model.ingest("rst:0x1 (POWERON_RESET),boot:")
        self.assertEqual(model.pools, {})
        self.assertEqual(model.stacks, {})
        self.assertTrue(model.history[-1][1] is None)
        model.ingest("Reset reason: POWER_ON")
        self.assertEqual(model.boot_number, 1)
        model.ingest(
            "[MEM][periodic] INTERNAL bytes free=400 min=350 largest=300 total=1000"
        )
        model.mark_disconnected()
        self.assertEqual(model.pools, {})
        self.assertTrue(model.history[-1][1] is None)


if __name__ == "__main__":
    unittest.main()
