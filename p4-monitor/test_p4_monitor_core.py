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

    def test_freshness_three_states(self):
        model = MonitorModel()
        self.assertEqual(model.freshness(None, "sys"), ("当前固件未提供", "missing"))
        now = datetime(2026, 12, 23, 12, 0, 10)
        updated = datetime(2026, 12, 23, 12, 0, 0)
        self.assertEqual(model.freshness(updated, "sys", now=now), ("正常", "ok"))
        old = datetime(2026, 12, 23, 11, 59, 0)
        text, level = model.freshness(old, "sys", now=now)
        self.assertEqual(level, "stale")
        self.assertIn("过期", text)

    def test_capture_break_records_and_breaks_trend(self):
        model = MonitorModel()
        model.start_connection()
        model.ingest("[MEM][periodic] PSRAM bytes free=1000 min=900 largest=800 total=2000")
        self.assertEqual(len(model.capture_breaks), 0)
        model.mark_disconnected()
        self.assertEqual(len(model.capture_breaks), 1)
        self.assertEqual(model.capture_breaks[-1][1], "串口断开")
        self.assertTrue(model.history[-1][1] is None)

    def test_parses_diag_sections(self):
        model = MonitorModel()
        model.ingest(
            "[P4-DIAG][sys] stage=periodic int_free=200000 int_largest=100000 int_min=190000 "
            "dma_free=90000 psram_free=10000000 psram_largest=9000000 psram_min=9800000 "
            "wifi_link=3 rssi=-60 c6_chip=esp32c6 c6_valid=1 c6_fw=1.2.3 uptime_ms=123456 "
            "rst=TASK_WDT"
        )
        model.ingest(
            "[P4-DIAG][cpu] stage=periodic idle_pct=87.5 task_count=14 stk_min=mem_info:1540 "
            "top1=LVGL:1.2% top2=cruise_io:0.8%"
        )
        model.ingest("[P4-DIAG][map] action=release freed_bytes=4194304")
        model.ingest("[P4-DIAG][app] name=Cruise action=run id=3 us=8800")
        model.ingest("[P4-DIAG][stage] tag=cruise.fetch.http app=Cruise id=3 us=120000")
        model.ingest("[P4-DIAG][stage] tag=cruise.fetch.http app=Cruise id=3 us=240000")
        model.ingest("[P4-DIAG][mem] size=131072 caps=SPIRAM free=1000 largest=500 task=cruise_io")
        self.assertEqual(model.diag_sys["int_free"], 200000)
        self.assertEqual(model.diag_sys["_stage"], "periodic")
        self.assertEqual(model.diag_sys["rst"], "TASK_WDT")
        self.assertEqual(model.diag_cpu["idle_pct"], 87.5)
        self.assertEqual(model.diag_cpu["stk_min"], "mem_info:1540")
        self.assertEqual(model.diag_cpu["top1"], "LVGL:1.2%")
        self.assertEqual(model.diag_map["freed_bytes"], 4194304)
        self.assertEqual(model.app_events[-1]["action"], "run")
        summary = model.stage_summary("cruise.fetch.http")
        self.assertEqual(summary["count"], 2)
        self.assertEqual(summary["avg_us"], 180000)
        self.assertEqual(summary["max_us"], 240000)
        self.assertEqual(model.mem_failure_count, 1)
        self.assertEqual(model.mem_failures[-1]["size"], 131072)
        self.assertEqual(model.events[-1][1], "错误")

    def test_parses_aggregated_stage_lines(self):
        model = MonitorModel()
        model.ingest("[P4-DIAG][stage] tag=cruise.fetch app=Cruise id=-1 n=10 us=4000 max=15000")
        model.ingest("[P4-DIAG][stage] tag=cruise.fetch app=Cruise id=-1 n=5 us=2000 max=6000")
        summary = model.stage_summary("cruise.fetch")
        self.assertEqual(summary["count"], 15)
        self.assertEqual(summary["avg_us"], 10000 / 3.0)
        self.assertEqual(summary["max_us"], 15000)
        self.assertEqual(summary["last_us"], 2000)

    def test_first_cpu_sample_without_idle_pct_and_stack_window(self):
        model = MonitorModel()
        model.ingest("[P4-DIAG][cpu] stage=startup_complete task_count=12 stk_min=IDLE0:1200")
        self.assertNotIn("idle_pct", model.diag_cpu)
        self.assertEqual(model.diag_cpu["stk_min"], "IDLE0:1200")
        now = datetime(2026, 12, 23, 12, 0, 35)
        updated = datetime(2026, 12, 23, 12, 0, 0)
        # 任务栈约 30 秒刷新一次，35 秒时仍在 stack 窗口内，但已超过 sys 窗口。
        self.assertEqual(model.freshness(updated, "stack", now=now), ("正常", "ok"))
        self.assertEqual(model.freshness(updated, "sys", now=now)[1], "stale")

    def test_pool_warning_reports_threshold_source(self):
        from p4_monitor_core import pool_warning

        psram_ok = {"free": 20 * 1024 * 1024, "largest": 10 * 1024 * 1024, "total": 32 * 1024 * 1024}
        warn, note = pool_warning("PSRAM", psram_ok)
        self.assertFalse(warn)
        self.assertIn("cacheReserveLow", note)
        psram_low = {"free": 1024 * 1024, "largest": 1024 * 1024, "total": 32 * 1024 * 1024}
        warn, _note = pool_warning("PSRAM", psram_low)
        self.assertTrue(warn)
        internal = {"free": 100, "largest": 80, "total": 1000}
        warn, note = pool_warning("INTERNAL", internal)
        self.assertTrue(warn)
        self.assertIn("监控器经验阈值", note)

    def test_parses_other_app_stage_tags(self):
        model = MonitorModel()
        model.ingest("[P4-DIAG][stage] tag=video.scan app=VideoPlayer id=5 us=42000")
        model.ingest("[P4-DIAG][app] name=VideoPlayer action=run id=5 us=52000")
        summary = model.stage_summary("video.scan")
        self.assertEqual(summary["count"], 1)
        self.assertEqual(summary["avg_us"], 42000)
        self.assertEqual(summary["app"], "VideoPlayer")
        self.assertEqual(model.app_events[-1]["action"], "run")


if __name__ == "__main__":
    unittest.main()
