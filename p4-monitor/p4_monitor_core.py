import re
from collections import deque
from datetime import datetime


MEMORY_PATTERN = re.compile(
    r"\[MEM\]\[(?P<stage>[^\]]+)\]\s+"
    r"(?P<pool>INTERNAL|DMA|PSRAM)\s+bytes\s+"
    r"free=(?P<free>\d+)\s+min=(?P<minimum>\d+)\s+"
    r"largest=(?P<largest>\d+)\s+total=(?P<total>\d+)"
)
STACK_PATTERN = re.compile(r"(?P<task>[A-Za-z0-9_-]+)_free=(?P<free>\d+)\s+bytes")
MEM_INFO_STACK_PATTERN = re.compile(r"mem_info_stack_free=(\d+)\s+bytes")
MAP_HTTP_PATTERN = re.compile(r"map_http_used=(\d+)")
CRUISE_PATTERN = re.compile(
    r"\[P4-MEM\]\[Cruise\]\s+"
    r"tiles=(?P<tiles>\d+/\d+)\s+tile_bytes=(?P<tile_bytes>\d+)\s+"
    r"pending=(?P<pending>\d+)\s+pending_bytes=(?P<pending_bytes>\d+)\s+"
    r"cache=(?P<cache>\d+)\s+hold=(?P<hold>\d+)\s+"
    r"blocked=(?P<blocked>\d+)\s+guard=(?P<guard>\d+)\s+"
    r"psram_free=(?P<psram_free>\d+)\s+largest=(?P<largest>\d+)"
)

DIAG_LINE_PATTERN = re.compile(
    r"\[P4-DIAG\]\[(?P<section>sys|cpu|map|app|stage|mem)\]\s+(?P<body>.+?)\s*$"
)
KEY_VALUE_PATTERN = re.compile(r"(?P<key>[A-Za-z_][A-Za-z0-9_]*)=(?P<value>[^\s]+)")

ERROR_TERMS = (
    "panic",
    "guru meditation",
    "brownout",
    "error:",
    "abort() was called",
    "assert failed",
    "failed",
    "esp_err_no_mem",
    "heap_caps_malloc failed",
    "malloc failed",
    "out of memory",
    "failed to create",
    "task creation failed",
    "可用内存不足",
)
WARNING_TERMS = ("warning", " warn", " w (", "retry", "重试", "警告", "丢弃")
ROM_RESET_PATTERN = re.compile(r"\brst:", re.IGNORECASE)
FIRMWARE_RESET_PATTERN = re.compile(r"\bReset reason:", re.IGNORECASE)

# 判定“过期”的时间窗（秒）。来自固件的周期输出间隔：
# [P4-DIAG][sys] 与 [P4-DIAG][cpu] 每 5 秒、任务栈明细约 30 秒、Cruise 内存每 5 秒、地图阶段按需触发。
FRESHNESS_WINDOWS = {
    "sys": 15.0,
    "cpu": 20.0,
    "stack": 45.0,
    "cruise": 20.0,
    "map": 120.0,
    "stage": 180.0,
}

# 告警阈值与来源，避免把监控器经验值当成固件阈值。
THRESHOLD_NOTES = {
    "INTERNAL": "已用 ≥ 75% 告警：监控器经验阈值，固件未定义此项",
    "DMA": "已用 ≥ 75% 告警：监控器经验阈值，固件未定义此项",
    "PSRAM": "空闲 < 8 MiB + 128 KiB 或最大连续块 < 256 KiB 告警：来源固件 Cruise cacheReserveLow()",
}
PSRAM_RESERVE_BYTES = 8 * 1024 * 1024
PSRAM_TILE_BYTES = 131072
PSRAM_LARGEST_MIN = 262144


def classify_line(line):
    lowered = line.lower()
    if (
        any(term in lowered for term in ERROR_TERMS)
        or re.search(r"\brst:", lowered)
        or re.search(r"\bE\s*\(\d+\)", line)
    ):
        return "错误"
    if any(term in lowered for term in WARNING_TERMS):
        return "警告"
    return "信息"


def format_bytes(value):
    if value is None:
        return "暂无数据"
    if value >= 1024 * 1024:
        return "{:.2f} MiB".format(value / (1024 * 1024))
    if value >= 1024:
        return "{:.1f} KiB".format(value / 1024)
    return "{} B".format(value)


def parse_key_values(body):
    result = {}
    for match in KEY_VALUE_PATTERN.finditer(body):
        result[match.group("key")] = match.group("value")
    return result


def to_number(text):
    if text is None:
        return None
    try:
        return int(text)
    except (TypeError, ValueError):
        pass
    try:
        return float(text)
    except (TypeError, ValueError):
        return text


class SerialLineFramer:
    def __init__(self, max_line_bytes=8192):
        if max_line_bytes < 1:
            raise ValueError("max_line_bytes must be positive")
        self.max_line_bytes = max_line_bytes
        self._partial = bytearray()
        self._discarding = False

    def feed(self, chunk):
        records = []
        for value in chunk:
            if self._discarding:
                if value == 0x0A:
                    self._discarding = False
                continue
            if value == 0x0A:
                if self._partial.endswith(b"\r"):
                    del self._partial[-1]
                records.append(("line", self._partial.decode("utf-8", errors="replace")))
                self._partial.clear()
            elif len(self._partial) >= self.max_line_bytes:
                self._partial.clear()
                self._discarding = True
                records.append(("overlong", self.max_line_bytes))
            else:
                self._partial.append(value)
        return records


class MonitorModel:
    def __init__(self, history_limit=180, event_limit=500, break_limit=200, app_event_limit=200):
        self.pools = {}
        self.pool_updated_at = {}
        self.stacks = {}
        self.stack_updated_at = {}
        self.mem_info_stack_free = None
        self.mem_info_stack_updated_at = None
        self.cruise = {}
        self.cruise_updated_at = None
        self.map_http_used = None
        self.map_http_updated_at = None
        self.diag_sys = {}
        self.diag_sys_at = None
        self.diag_cpu = {}
        self.diag_cpu_at = None
        self.diag_map = {}
        self.diag_map_at = None
        self.stages = {}
        self.mem_failures = deque(maxlen=50)
        self.mem_failure_count = 0
        self.app_events = deque(maxlen=app_event_limit)
        self.capture_breaks = deque(maxlen=break_limit)
        self.events = deque(maxlen=event_limit)
        self.history = deque(maxlen=history_limit)
        self.connected = False
        self.boot_number = 0
        self._awaiting_firmware_reset_reason = False

    # ---------- 采集完整性与新鲜度 ----------
    def note_break(self, reason, received_at=None):
        received_at = received_at or datetime.now()
        self.capture_breaks.append((received_at, reason))
        self.history.append((received_at, None))

    def freshness(self, updated_at, kind, now=None):
        """返回 (显示文字, 等级)。等级：ok 正常 / stale 过期 / missing 当前固件未提供。"""
        if updated_at is None:
            return ("当前固件未提供", "missing")
        now = now or datetime.now()
        age = max(0.0, (now - updated_at).total_seconds())
        window = FRESHNESS_WINDOWS.get(kind, 30.0)
        if age > window:
            return ("过期（{:.0f} 秒前）".format(age), "stale")
        return ("正常", "ok")

    def _expire_current(self, received_at=None):
        received_at = received_at or datetime.now()
        if not (self.pools or self.stacks or self.cruise or self.mem_info_stack_free is not None):
            return
        self.events.append((received_at, "警告", "上一段 P4 数据已过期"))
        self.pools = {}
        self.pool_updated_at = {}
        self.stacks = {}
        self.stack_updated_at = {}
        self.mem_info_stack_free = None
        self.mem_info_stack_updated_at = None
        self.cruise = {}
        self.cruise_updated_at = None
        self.map_http_used = None
        self.map_http_updated_at = None
        self.diag_sys = {}
        self.diag_sys_at = None
        self.diag_cpu = {}
        self.diag_cpu_at = None
        self.diag_map = {}
        self.diag_map_at = None
        self.stages = {}
        self.history.append((received_at, None))

    def start_connection(self, received_at=None):
        if self.connected:
            self._expire_current(received_at)
        self.connected = True
        self._awaiting_firmware_reset_reason = False

    def mark_disconnected(self, received_at=None):
        if self.connected:
            self._expire_current(received_at)
            self.note_break("串口断开", received_at)
        self.connected = False

    def _begin_boot(self, received_at):
        self._expire_current(received_at)
        self.note_break("设备重启", received_at)
        self.boot_number += 1
        self.events.append(
            (received_at, "警告", "设备启动分段 #{}".format(self.boot_number))
        )

    def ingest(self, line, received_at=None):
        received_at = received_at or datetime.now()
        severity = classify_line(line)
        self.events.append((received_at, severity, line))

        if ROM_RESET_PATTERN.search(line):
            self._begin_boot(received_at)
            self._awaiting_firmware_reset_reason = True
        elif FIRMWARE_RESET_PATTERN.search(line):
            if self._awaiting_firmware_reset_reason:
                self._awaiting_firmware_reset_reason = False
            else:
                self._begin_boot(received_at)

        memory_match = MEMORY_PATTERN.search(line)
        if memory_match:
            data = memory_match.groupdict()
            pool = data.pop("pool")
            data.pop("stage")
            data = {key: int(value) for key, value in data.items()}
            self.pools[pool] = data
            self.pool_updated_at[pool] = received_at
            if pool == "PSRAM":
                self.history.append(
                    (
                        received_at,
                        {
                            name: info["free"]
                            for name, info in self.pools.items()
                            if name in ("INTERNAL", "DMA", "PSRAM")
                        },
                    )
                )

        stack_match = STACK_PATTERN.search(line)
        if stack_match:
            task = stack_match.group("task")
            if task != "mem_info_stack":
                self.stacks[task] = int(stack_match.group("free"))
                self.stack_updated_at[task] = received_at

        mem_info_match = MEM_INFO_STACK_PATTERN.search(line)
        if mem_info_match:
            self.mem_info_stack_free = int(mem_info_match.group(1))
            self.mem_info_stack_updated_at = received_at

        map_http_match = MAP_HTTP_PATTERN.search(line)
        if map_http_match:
            self.map_http_used = int(map_http_match.group(1))
            self.map_http_updated_at = received_at

        cruise_match = CRUISE_PATTERN.search(line)
        if cruise_match:
            self.cruise = {
                key: (value if key == "tiles" else int(value))
                for key, value in cruise_match.groupdict().items()
            }
            self.cruise_updated_at = received_at

        diag_match = DIAG_LINE_PATTERN.search(line)
        if diag_match:
            self._ingest_diag(
                diag_match.group("section"), diag_match.group("body"), received_at, severity
            )

        return severity

    def _ingest_diag(self, section, body, received_at, severity):
        fields = parse_key_values(body)
        if section == "sys":
            self.diag_sys = {key: to_number(value) for key, value in fields.items()}
            self.diag_sys["_stage"] = self.diag_sys.pop("stage", "") or ""
            self.diag_sys_at = received_at
        elif section == "cpu":
            self.diag_cpu = {key: to_number(value) for key, value in fields.items()}
            self.diag_cpu_at = received_at
        elif section == "map":
            self.diag_map = {key: to_number(value) for key, value in fields.items()}
            self.diag_map_at = received_at
        elif section == "app":
            action = fields.get("action", "?")
            name = fields.get("name", "?")
            micros = to_number(fields.get("us"))
            self.app_events.append(
                {
                    "at": received_at,
                    "name": name,
                    "action": action,
                    "id": to_number(fields.get("id")),
                    "us": micros,
                    "severity": severity,
                }
            )
        elif section == "stage":
            tag = fields.get("tag", "?")
            micros = to_number(fields.get("us"))
            repeat = to_number(fields.get("n", 1))
            peak = to_number(fields.get("max"))
            entry = self.stages.get(tag)
            if entry is None:
                entry = {
                    "tag": tag,
                    "count": 0,
                    "sum_us": 0,
                    "min_us": None,
                    "max_us": None,
                    "last_us": None,
                }
                self.stages[tag] = entry
            if isinstance(micros, (int, float)):
                # 单次记录没有 n/max 字段；固件聚合行带 n=次数 us=平均 max=最大。
                samples = repeat if isinstance(repeat, int) and repeat > 0 else 1
                entry["count"] += samples
                entry["sum_us"] += micros * samples
                entry["last_us"] = micros
                worst = peak if isinstance(peak, (int, float)) else micros
                worst = max(micros, worst)
                entry["max_us"] = worst if entry["max_us"] is None else max(entry["max_us"], worst)
                entry["min_us"] = micros if entry["min_us"] is None else min(entry["min_us"], micros)
            entry["app"] = fields.get("app", entry.get("app", "-"))
            entry["updated_at"] = received_at
        elif section == "mem":
            size = to_number(fields.get("size"))
            caps = fields.get("caps", "?")
            self.mem_failure_count += 1
            self.mem_failures.append(
                {
                    "at": received_at,
                    "size": size,
                    "caps": caps,
                    "task": fields.get("task", "?"),
                    "free": to_number(fields.get("free")),
                    "largest": to_number(fields.get("largest")),
                }
            )
            self.events.append(
                (
                    received_at,
                    "错误",
                    "内存分配失败：请求 {} 字节 caps={} free={} largest={}".format(
                        size, caps, fields.get("free", "?"), fields.get("largest", "?")
                    ),
                )
            )

    def stage_summary(self, tag):
        entry = self.stages.get(tag)
        if not entry or not entry["count"]:
            return None
        return {
            "tag": tag,
            "count": entry["count"],
            "last_us": entry["last_us"],
            "avg_us": entry["sum_us"] / float(entry["count"]),
            "max_us": entry["max_us"],
            "min_us": entry["min_us"],
            "app": entry.get("app", "-"),
            "updated_at": entry.get("updated_at"),
        }


def used_percent(pool):
    if not pool or pool["total"] <= 0:
        return None
    return max(0.0, min(100.0, (pool["total"] - pool["free"]) * 100.0 / pool["total"]))


def pool_warning(pool_name, pool):
    """按来源明确的阈值判断是否需要告警，返回 (是否告警, 阈值说明)。"""
    if not pool:
        return (False, THRESHOLD_NOTES.get(pool_name, ""))
    if pool_name == "PSRAM":
        low = pool["free"] < PSRAM_RESERVE_BYTES + PSRAM_TILE_BYTES or pool["largest"] < PSRAM_LARGEST_MIN
        return (low, THRESHOLD_NOTES["PSRAM"])
    percent = used_percent(pool)
    warn = percent is not None and percent >= 75.0
    return (warn, THRESHOLD_NOTES.get(pool_name, ""))
