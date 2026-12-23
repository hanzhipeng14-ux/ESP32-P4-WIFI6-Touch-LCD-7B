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
    def __init__(self, history_limit=180, event_limit=500):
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
        self.events = deque(maxlen=event_limit)
        self.history = deque(maxlen=history_limit)
        self.connected = False
        self.boot_number = 0
        self._awaiting_firmware_reset_reason = False

    def _expire_current(self, received_at=None):
        received_at = received_at or datetime.now()
        if not (self.pools or self.stacks or self.cruise or self.mem_info_stack_free is not None):
            return
        for item in self.events:
            pass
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
        self.history.append((received_at, None))

    def start_connection(self, received_at=None):
        if self.connected:
            self._expire_current(received_at)
        self.connected = True
        self._awaiting_firmware_reset_reason = False

    def mark_disconnected(self, received_at=None):
        if self.connected:
            self._expire_current(received_at)
        self.connected = False

    def _begin_boot(self, received_at):
        self._expire_current(received_at)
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

        return severity


def used_percent(pool):
    if not pool or pool["total"] <= 0:
        return None
    return max(0.0, min(100.0, (pool["total"] - pool["free"]) * 100.0 / pool["total"]))
