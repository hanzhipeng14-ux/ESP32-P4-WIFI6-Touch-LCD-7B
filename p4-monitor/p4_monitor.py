import queue
import os
import re
import threading
import tkinter as tk
import time
from datetime import datetime
from pathlib import Path
from tkinter import filedialog, messagebox, ttk

from p4_monitor_core import (
    MonitorModel,
    SerialLineFramer,
    classify_line,
    format_bytes,
    pool_warning,
    used_percent,
)


APP_TITLE = "P4 真机监控器"
POLL_MS = 100
SERIAL_TIMEOUT = 0.5
READ_CHUNK_BYTES = 4096
MAX_PENDING_MESSAGES = 2048
MAX_RECORDS_PER_POLL = 500
LOG_FLUSH_INTERVAL = 1.0
LOG_RETENTION_DAYS = 7
BAUD_RATES = ("2000000", "115200", "921600", "460800", "230400")
AUTO_PORT = "COM6"
AUTO_BAUD = "2000000"
AUTO_START_DELAY_MS = 300
AUTO_RETRY_MS = 2000
POOL_NAMES = ("INTERNAL", "DMA", "PSRAM")
EVENT_COLORS = {"信息": "#cbd5e1", "警告": "#fbbf24", "错误": "#fb7185", "断点": "#fb923c"}
MISSING_TEXT = "当前固件未提供"


def available_ports():
    try:
        from serial.tools import list_ports
    except ImportError as exc:
        raise RuntimeError(
            "缺少 pyserial。请在 p4-monitor 目录运行：python -m pip install -r requirements.txt"
        ) from exc
    return sorted(port.device for port in list_ports.comports())


class SerialReader(threading.Thread):
    def __init__(self, port, baud, data_messages, control_messages, stop_event, log_directory=None):
        super().__init__(name="p4-serial-reader", daemon=True)
        self.port = port
        self.baud = baud
        self.data_messages = data_messages
        self.control_messages = control_messages
        self.stop_event = stop_event
        self.log_directory = Path(log_directory) if log_directory else None
        self.reason = "已断开"
        self.log_path = None

    def run(self):
        dropped_lines = 0
        log_file = None
        connection = None
        framer = SerialLineFramer()
        last_flush = time.monotonic()

        def enqueue(record):
            nonlocal dropped_lines
            if dropped_lines:
                try:
                    self.data_messages.put_nowait(("dropped", dropped_lines))
                    dropped_lines = 0
                except queue.Full:
                    return
            try:
                self.data_messages.put_nowait(record)
            except queue.Full:
                dropped_lines += 1

        try:
            import serial

            connection = serial.Serial(port=None, baudrate=self.baud, timeout=SERIAL_TIMEOUT)
            connection.port = self.port
            connection.dtr = False
            connection.rts = False
            connection.open()
            self.log_path = self._create_log_path()
            try:
                log_file = self.log_path.open("xb")
            except OSError as exc:
                self.control_messages.put(("log_error", "无法创建会话日志 {}: {}".format(self.log_path, exc)))
                self.log_path = None
            self.control_messages.put(
                ("connected", self.port, self.baud, str(self.log_path) if self.log_path else None)
            )
            while not self.stop_event.is_set():
                raw = connection.read(READ_CHUNK_BYTES)
                if not raw:
                    continue
                if log_file:
                    try:
                        log_file.write(raw)
                        if time.monotonic() - last_flush >= LOG_FLUSH_INTERVAL:
                            log_file.flush()
                            last_flush = time.monotonic()
                    except OSError as exc:
                        self.control_messages.put(
                            ("log_error", "会话日志写入失败，后续串口数据未保存: {}".format(exc))
                        )
                        try:
                            log_file.close()
                        except OSError:
                            pass
                        log_file = None
                for kind, value in framer.feed(raw):
                    if kind == "line":
                        enqueue(("line", value))
                    else:
                        enqueue(("overlong", value))
            self.reason = "已由用户断开"
        except ImportError:
            self.reason = "缺少 pyserial，请安装 requirements.txt 后重试"
            self.control_messages.put(("error", self.reason))
        except (OSError, ValueError) as exc:
            self.reason = "{}: {}".format(type(exc).__name__, exc)
            self.control_messages.put(("error", self.reason))
        finally:
            if log_file:
                try:
                    log_file.flush()
                    log_file.close()
                except OSError as exc:
                    self.control_messages.put(("log_error", "关闭会话日志失败: {}".format(exc)))
            if connection and getattr(connection, "is_open", False):
                try:
                    connection.close()
                except (OSError, ValueError) as exc:
                    self.control_messages.put(("error", "释放串口 {} 失败: {}".format(self.port, exc)))
                    self.reason = "释放串口失败"
            if dropped_lines:
                try:
                    self.data_messages.put_nowait(("dropped", dropped_lines))
                except queue.Full:
                    self.control_messages.put(("warning", "串口数据队列满，丢弃 {} 行".format(dropped_lines)))

    def _create_log_path(self):
        if self.log_directory:
            root = self.log_directory
        else:
            local_app_data = os.environ.get("LOCALAPPDATA")
            root = (Path(local_app_data) if local_app_data else Path.home() / "AppData" / "Local")
            root = root / "P4Monitor" / "logs"
        root.mkdir(parents=True, exist_ok=True)
        self._prune_old_logs(root)
        safe_port = re.sub(r"[^A-Za-z0-9_-]", "_", self.port)
        timestamp = datetime.now().strftime("%Y%m%d-%H%M%S-%f")
        return root / "p4-{}-{}-{}.log".format(safe_port, timestamp, os.getpid())

    def _prune_old_logs(self, root):
        """只保留最近 LOG_RETENTION_DAYS 天的会话日志，更早的删除。"""
        cutoff = time.time() - LOG_RETENTION_DAYS * 86400
        for path in root.glob("p4-*.log"):
            try:
                if path.is_file() and path.stat().st_mtime < cutoff:
                    path.unlink()
            except OSError:
                pass


def load_log_file(path):
    """读取已保存的原始串口日志，返回 (model, lines)。"""
    raw = Path(path).read_bytes()
    framer = SerialLineFramer()
    lines = []
    for kind, value in framer.feed(raw):
        if kind == "line":
            lines.append(value)
        else:
            lines.append("[监控器] 单行超过 {} 字节，已跳过".format(value))
    model = MonitorModel()
    for line in lines:
        model.ingest(line)
    return model, lines


class P4MonitorApp:
    def __init__(self, root):
        self.root = root
        self.root.title(APP_TITLE)
        self.root.geometry("1380x920")
        self.root.minsize(1080, 720)
        self.root.configure(bg="#0b1220")

        self.model = MonitorModel()
        self.data_messages = queue.Queue(maxsize=MAX_PENDING_MESSAGES)
        self.control_messages = queue.SimpleQueue()
        self.reader = None
        self.stop_event = None
        self.connected = False
        self.connecting = False
        self.closing = False
        self.auto_connect = True
        self.auto_retry_job = None
        self._auto_last_error = None
        self.event_filter = tk.StringVar(value="全部日志")
        self._displayed_filter = self.event_filter.get()
        self.port_choice = tk.StringVar(value="COM6")
        self.baud_choice = tk.StringVar(value="2000000")
        self.connection_text = tk.StringVar(value="未连接")
        self.break_text = tk.StringVar(value="采样断点：0 处")
        self.memory_note = tk.StringVar(value="选择内存行可查看该项告警阈值来源")
        self.offline_mode = False
        self.offline_lines = []
        self.offline_path = None
        self.offline_start = tk.StringVar(value="1")
        self.offline_end = tk.StringVar(value="1")
        self._shown_breaks = 0
        self._pool_notes = {}

        self._configure_style()
        self._build_ui()
        self.refresh_ports()
        self._schedule_poll()
        self.root.protocol("WM_DELETE_WINDOW", self.close)
        self.root.after(AUTO_START_DELAY_MS, self._auto_connect_tick)

    def _configure_style(self):
        style = ttk.Style(self.root)
        style.theme_use("clam")
        style.configure("TFrame", background="#0b1220")
        style.configure("TLabelframe", background="#0b1220", foreground="#cbd5e1")
        style.configure("TLabelframe.Label", background="#0b1220", foreground="#94a3b8")
        style.configure("TLabel", background="#0b1220", foreground="#cbd5e1")
        style.configure("TButton", padding=(10, 5))
        style.configure("TCombobox", fieldbackground="#111c2e", foreground="#e2e8f0")
        style.configure("TNotebook", background="#0b1220", borderwidth=0)
        style.configure("TNotebook.Tab", background="#111c2e", foreground="#cbd5e1", padding=(12, 5))
        style.map("TNotebook.Tab", background=[("selected", "#1e293b")])
        style.configure(
            "Treeview",
            background="#111c2e",
            fieldbackground="#111c2e",
            foreground="#e2e8f0",
            rowheight=25,
            borderwidth=0,
        )
        style.configure("Treeview.Heading", background="#1e293b", foreground="#cbd5e1")
        style.map("Treeview", background=[("selected", "#1d4ed8")])

    def _build_ui(self):
        outer = ttk.Frame(self.root, padding=12)
        outer.pack(fill="both", expand=True)

        header = ttk.Frame(outer)
        header.pack(fill="x", pady=(0, 9))
        ttk.Label(header, text="P4 真机监控器", font=("Segoe UI", 18, "bold")).pack(side="left")
        ttk.Label(
            header,
            text="只读取固件已有串口日志；未输出的项目显示“" + MISSING_TEXT + "”",
            foreground="#94a3b8",
        ).pack(side="left", padx=(16, 0), pady=(6, 0))

        connection = ttk.LabelFrame(outer, text="串口连接", padding=8)
        connection.pack(fill="x", pady=(0, 9))
        ttk.Label(connection, text="端口").pack(side="left")
        self.port_box = ttk.Combobox(
            connection,
            textvariable=self.port_choice,
            values=("COM6",),
            width=12,
            state="normal",
        )
        self.port_box.pack(side="left", padx=(5, 6))
        ttk.Button(connection, text="刷新端口", command=self.refresh_ports).pack(side="left")
        ttk.Label(connection, text="波特率").pack(side="left", padx=(16, 4))
        self.baud_box = ttk.Combobox(
            connection,
            textvariable=self.baud_choice,
            values=BAUD_RATES,
            width=11,
            state="normal",
        )
        self.baud_box.pack(side="left", padx=(0, 6))
        self.connect_button = ttk.Button(connection, text="连接", command=self.connect)
        self.connect_button.pack(side="left")
        self.disconnect_button = ttk.Button(
            connection, text="断开", command=self.disconnect, state="disabled"
        )
        self.disconnect_button.pack(side="left", padx=(6, 12))
        ttk.Label(connection, textvariable=self.connection_text).pack(side="left")
        ttk.Label(connection, textvariable=self.break_text, foreground="#fb923c").pack(
            side="left", padx=(16, 0)
        )
        ttk.Label(
            connection,
            text="提示：刷机前请先断开；COM 端口同一时间通常只能由一个程序占用",
            foreground="#fbbf24",
        ).pack(side="right", padx=(8, 0))

        memory_frame = ttk.LabelFrame(outer, text="内存概览", padding=7)
        memory_frame.pack(fill="x", pady=(0, 9))
        columns = ("内存池", "已用", "空闲", "最低空闲", "最大连续块", "总量", "更新时间", "数据状态")
        self.memory_tree = ttk.Treeview(
            memory_frame, columns=columns, show="headings", height=3, selectmode="browse"
        )
        for column, width in zip(columns, (100, 100, 120, 120, 130, 120, 170, 150)):
            self.memory_tree.heading(column, text=column)
            self.memory_tree.column(column, width=width, anchor="center", stretch=True)
        self.memory_tree.pack(fill="x")
        self.memory_tree.tag_configure("warn", foreground="#fbbf24")
        self.memory_tree.tag_configure("normal", foreground="#e2e8f0")
        self.memory_tree.tag_configure("muted", foreground="#64748b")
        self.memory_tree.bind("<<TreeviewSelect>>", self._on_pool_select)
        ttk.Label(
            memory_frame,
            textvariable=self.memory_note,
            foreground="#94a3b8",
        ).pack(anchor="w", pady=(5, 0))

        middle = ttk.Panedwindow(outer, orient="horizontal")
        middle.pack(fill="both", expand=True, pady=(0, 9))

        chart_frame = ttk.LabelFrame(middle, text="内存空闲趋势（最近 15 分钟）", padding=8)
        middle.add(chart_frame, weight=3)
        self.chart = tk.Canvas(
            chart_frame, height=245, bg="#0f172a", highlightthickness=0
        )
        self.chart.pack(fill="both", expand=True)
        self.chart.bind("<Configure>", lambda _event: self.draw_chart())

        self.notebook = ttk.Notebook(middle)
        middle.add(self.notebook, weight=2)

        runtime_frame = ttk.Frame(self.notebook, padding=4)
        self.notebook.add(runtime_frame, text="运行状态与任务栈")
        runtime_columns = ("项目", "当前值", "更新时间", "数据状态")
        self.runtime_tree = ttk.Treeview(
            runtime_frame, columns=runtime_columns, show="headings", height=9, selectmode="none"
        )
        for column, width in zip(runtime_columns, (160, 170, 90, 120)):
            self.runtime_tree.heading(column, text=column)
            self.runtime_tree.column(column, width=width, anchor="w", stretch=True)
        self.runtime_tree.pack(fill="both", expand=True)
        self.runtime_tree.tag_configure("warn", foreground="#fbbf24")
        self.runtime_tree.tag_configure("normal", foreground="#e2e8f0")
        self.runtime_tree.tag_configure("muted", foreground="#64748b")

        diag_frame = ttk.Frame(self.notebook, padding=4)
        self.notebook.add(diag_frame, text="诊断")
        diag_columns = ("项目", "当前值", "更新时间", "数据状态")
        self.diag_tree = ttk.Treeview(
            diag_frame, columns=diag_columns, show="headings", height=7, selectmode="none"
        )
        for column, width in zip(diag_columns, (150, 220, 90, 120)):
            self.diag_tree.heading(column, text=column)
            self.diag_tree.column(column, width=width, anchor="w", stretch=True)
        self.diag_tree.pack(fill="both", expand=True)
        self.diag_tree.tag_configure("warn", foreground="#fbbf24")
        self.diag_tree.tag_configure("normal", foreground="#e2e8f0")
        self.diag_tree.tag_configure("muted", foreground="#64748b")
        self.diag_tree.tag_configure("error", foreground="#fb7185")

        stage_columns = ("阶段", "应用", "次数", "最近(ms)", "平均(ms)", "最大(ms)", "更新时间")
        self.stage_tree = ttk.Treeview(
            diag_frame, columns=stage_columns, show="headings", height=6, selectmode="none"
        )
        for column, width in zip(stage_columns, (150, 80, 55, 80, 80, 80, 80)):
            self.stage_tree.heading(column, text=column)
            self.stage_tree.column(column, width=width, anchor="w", stretch=True)
        self.stage_tree.pack(fill="both", expand=True, pady=(6, 0))

        app_columns = ("时间", "应用", "动作", "耗时(ms)", "编号")
        self.app_tree = ttk.Treeview(
            diag_frame, columns=app_columns, show="headings", height=5, selectmode="none"
        )
        for column, width in zip(app_columns, (90, 120, 80, 80, 60)):
            self.app_tree.heading(column, text=column)
            self.app_tree.column(column, width=width, anchor="w", stretch=True)
        self.app_tree.pack(fill="both", expand=True, pady=(6, 0))

        logs_frame = ttk.LabelFrame(outer, text="串口日志与异常事件", padding=7)
        logs_frame.pack(fill="both", expand=True)
        log_toolbar = ttk.Frame(logs_frame)
        log_toolbar.pack(fill="x", pady=(0, 5))
        ttk.Label(log_toolbar, text="显示").pack(side="left")
        filter_box = ttk.Combobox(
            log_toolbar,
            textvariable=self.event_filter,
            values=("全部日志", "仅警告与错误"),
            width=15,
            state="readonly",
        )
        filter_box.pack(side="left", padx=(5, 10))
        filter_box.bind("<<ComboboxSelected>>", lambda _event: self._on_filter_changed())
        ttk.Button(log_toolbar, text="清空日志", command=self.clear_events).pack(side="left")
        ttk.Button(log_toolbar, text="打开日志复盘", command=self.open_log).pack(side="left", padx=(8, 0))
        self.log_count = ttk.Label(log_toolbar, text="等待串口数据", foreground="#94a3b8")
        self.log_count.pack(side="right")

        self.offline_bar = ttk.Frame(logs_frame)
        ttk.Label(self.offline_bar, text="离线复盘：").pack(side="left")
        ttk.Label(self.offline_bar, text="起始行").pack(side="left", padx=(8, 2))
        ttk.Entry(self.offline_bar, textvariable=self.offline_start, width=8).pack(side="left")
        ttk.Label(self.offline_bar, text="结束行").pack(side="left", padx=(8, 2))
        ttk.Entry(self.offline_bar, textvariable=self.offline_end, width=8).pack(side="left")
        ttk.Button(self.offline_bar, text="应用区间", command=self.render_offline).pack(
            side="left", padx=(8, 0)
        )
        ttk.Button(self.offline_bar, text="导出问题区间", command=self.export_problem_range).pack(
            side="left", padx=(6, 0)
        )
        ttk.Button(self.offline_bar, text="退出离线", command=self.exit_offline).pack(
            side="left", padx=(6, 0)
        )
        self.offline_label = ttk.Label(self.offline_bar, text="", foreground="#94a3b8")
        self.offline_label.pack(side="left", padx=(10, 0))

        log_body = ttk.Frame(logs_frame)
        log_body.pack(fill="both", expand=True)
        self.log_text = tk.Text(
            log_body,
            height=9,
            wrap="none",
            bg="#020617",
            fg="#cbd5e1",
            insertbackground="#e2e8f0",
            relief="flat",
            font=("Consolas", 9),
            state="disabled",
        )
        scrollbar_y = ttk.Scrollbar(log_body, orient="vertical", command=self.log_text.yview)
        scrollbar_x = ttk.Scrollbar(logs_frame, orient="horizontal", command=self.log_text.xview)
        self.log_text.configure(yscrollcommand=scrollbar_y.set, xscrollcommand=scrollbar_x.set)
        self.log_text.pack(side="left", fill="both", expand=True)
        scrollbar_y.pack(side="right", fill="y")
        scrollbar_x.pack(fill="x")
        for tag, color in EVENT_COLORS.items():
            self.log_text.tag_configure(tag, foreground=color)

    def refresh_ports(self):
        selected = self.port_choice.get().strip() or "COM6"
        try:
            ports = available_ports()
            values = list(ports)
            if selected not in values:
                values.insert(0, selected)
            if "COM6" not in values:
                values.insert(0, "COM6")
            self.port_box.configure(values=values)
            self.port_choice.set(selected)
            self.connection_text.set("发现 {} 个串口".format(len(ports)))
        except RuntimeError as exc:
            self.port_box.configure(values=("COM6",))
            self.connection_text.set("串口依赖不可用")
            self._show_error(str(exc))

    def connect(self):
        if self.connected or self.connecting:
            return
        if self.offline_mode:
            self.exit_offline(silent=True)
        self._cancel_auto_retry()
        port = self.port_choice.get().strip()
        if not port:
            messagebox.showerror("串口错误", "请选择或输入 COM 端口。", parent=self.root)
            return
        try:
            baud = int(self.baud_choice.get().strip())
            if baud <= 0:
                raise ValueError
        except ValueError:
            messagebox.showerror("波特率错误", "请输入有效的正整数波特率。", parent=self.root)
            return

        self.connecting = True
        self.connection_text.set("正在连接 {} ...".format(port))
        self.connect_button.configure(state="disabled")
        self.disconnect_button.configure(state="normal")
        self.stop_event = threading.Event()
        self.reader = SerialReader(
            port,
            baud,
            self.data_messages,
            self.control_messages,
            self.stop_event,
        )
        self.reader.start()

    def disconnect(self):
        self.auto_connect = False
        self._cancel_auto_retry()
        if self.stop_event:
            self.stop_event.set()
            self.connection_text.set("正在断开...")

    def _cancel_auto_retry(self):
        if self.auto_retry_job is not None:
            try:
                self.root.after_cancel(self.auto_retry_job)
            except tk.TclError:
                pass
            self.auto_retry_job = None

    def _schedule_auto_retry(self):
        if self.closing or not self.auto_connect or self.auto_retry_job is not None:
            return
        self.auto_retry_job = self.root.after(AUTO_RETRY_MS, self._auto_connect_tick)

    def _auto_wait(self, reason, detail=None):
        self.connection_text.set("自动连接 {}：{}".format(AUTO_PORT, reason))
        text = detail or reason
        if text != self._auto_last_error:
            self._auto_last_error = text
            self.model.ingest("自动连接: {}".format(text))
            self.render_events()

    def _auto_connect_tick(self):
        self.auto_retry_job = None
        if self.closing or not self.auto_connect or self.connected or self.connecting:
            return
        try:
            ports = available_ports()
        except RuntimeError as exc:
            self._auto_wait("串口依赖不可用", str(exc))
            self._schedule_auto_retry()
            return
        if AUTO_PORT not in ports:
            self._auto_wait("等待 {} 接入".format(AUTO_PORT))
            self._schedule_auto_retry()
            return
        self.port_choice.set(AUTO_PORT)
        self.baud_choice.set(AUTO_BAUD)
        self.connect()

    def _schedule_poll(self):
        if self.closing:
            return
        self.root.after(POLL_MS, self._poll_messages)

    def _poll_messages(self):
        changed = False
        new_events = []
        while True:
            try:
                message = self.control_messages.get_nowait()
            except queue.Empty:
                break
            kind = message[0]
            if kind == "connected":
                self.connected = True
                self.connecting = False
                self._auto_last_error = None
                self.model.start_connection()
                log_status = "；日志 {}".format(message[3]) if message[3] else "；会话日志不可用"
                self.connection_text.set(
                    "已连接 {} @ {} baud{}".format(message[1], message[2], log_status)
                )
                self.connect_button.configure(state="disabled")
                self.disconnect_button.configure(state="normal")
                changed = True
            elif kind == "error":
                self._show_error(message[1])
            elif kind == "log_error":
                self._show_error(message[1])
            elif kind == "warning":
                self._show_error(message[1])
            elif kind == "offline_ready":
                self._apply_offline(message[1], message[2], message[3])
                changed = True
            elif kind == "offline_error":
                messagebox.showerror("打开日志失败", message[1], parent=self.root)

        processed = 0
        if not self.offline_mode:
            while processed < MAX_RECORDS_PER_POLL:
                try:
                    message = self.data_messages.get_nowait()
                except queue.Empty:
                    break
                processed += 1
                kind = message[0]
                if kind == "line":
                    self.model.ingest(message[1])
                    new_events.append(self.model.events[-1])
                    changed = True
                elif kind == "dropped":
                    self.model.note_break("监控器队列过载，丢弃 {} 行".format(message[1]))
                    self.model.ingest("监控器警告：串口数据过载，丢弃 {} 行日志".format(message[1]))
                    new_events.append(self.model.events[-1])
                    changed = True
                elif kind == "overlong":
                    text = "串口记录超过 {} 字节，已跳过至下一换行".format(message[1])
                    self.model.note_break("超长行跳过")
                    self.model.ingest(text)
                    new_events.append(self.model.events[-1])
                    changed = True

        if self.reader and not self.reader.is_alive():
            reason = self.reader.reason
            if not self.closing:
                was_connected = self.connected
                self.connected = False
                self.connecting = False
                self.model.mark_disconnected()
                if was_connected and self.auto_connect:
                    self._auto_wait("{}，{} 秒后重试".format(reason, AUTO_RETRY_MS // 1000), reason)
                    self._schedule_auto_retry()
                elif self.auto_connect:
                    self._auto_wait("{}，{} 秒后重试".format(reason, AUTO_RETRY_MS // 1000), reason)
                    self._schedule_auto_retry()
                else:
                    self.connection_text.set(reason)
                self.connect_button.configure(state="normal")
                self.disconnect_button.configure(state="disabled")
                changed = True
            self.reader = None
            self.stop_event = None
            if self.closing:
                self.root.destroy()
                return

        if changed:
            self.append_events(new_events)
            self.append_break_markers()
            self.render_status()
            self.draw_chart()
        self._schedule_poll()

    def _show_error(self, message):
        if self.auto_connect:
            self._auto_wait("{}，{} 秒后重试".format(message, AUTO_RETRY_MS // 1000), message)
            self._schedule_auto_retry()
            return
        self.connection_text.set("连接错误")
        self.model.ingest("串口错误: {}".format(message))
        self.render_events()

    def _fresh_cell(self, updated_at, kind):
        if self.offline_mode:
            return ("离线日志", "muted")
        text, level = self.model.freshness(updated_at, kind)
        tag = {"ok": "normal", "stale": "warn", "missing": "muted"}.get(level, "normal")
        return (text, tag)

    def _fmt_time(self, updated_at):
        return updated_at.strftime("%H:%M:%S") if updated_at else MISSING_TEXT

    def _fmt_ms(self, micros):
        if micros is None:
            return "暂无数据"
        return "{:.1f}".format(micros / 1000.0)

    def _on_pool_select(self, _event=None):
        selection = self.memory_tree.selection()
        if selection:
            note = self._pool_notes.get(selection[0], "")
            if note:
                self.memory_note.set(note)

    def render_status(self):
        for item in self.memory_tree.get_children():
            self.memory_tree.delete(item)
        self._pool_notes = {}
        for pool_name in POOL_NAMES:
            pool = self.model.pools.get(pool_name)
            fresh_text, fresh_tag = self._fresh_cell(self.model.pool_updated_at.get(pool_name), "sys")
            warn, note = pool_warning(pool_name, pool)
            self._pool_notes[pool_name] = note
            if not pool:
                self.memory_tree.insert(
                    "",
                    "end",
                    iid=pool_name,
                    values=(pool_name, "暂无数据", "暂无数据", "暂无数据", "暂无数据", "暂无数据", MISSING_TEXT, fresh_text),
                    tags=("muted",),
                )
                continue
            percent = used_percent(pool)
            percent_text = "暂无数据" if percent is None else "{:.1f}%".format(percent)
            tag = "warn" if warn else "normal"
            self.memory_tree.insert(
                "",
                "end",
                iid=pool_name,
                values=(
                    pool_name,
                    percent_text,
                    format_bytes(pool["free"]),
                    format_bytes(pool["minimum"]),
                    format_bytes(pool["largest"]),
                    format_bytes(pool["total"]),
                    self._fmt_time(self.model.pool_updated_at.get(pool_name)),
                    fresh_text,
                ),
                tags=(tag if fresh_tag != "muted" else "muted",),
            )
        selection = self.memory_tree.selection()
        pool_name = selection[0] if selection else POOL_NAMES[0]
        note = self._pool_notes.get(pool_name, "")
        self.memory_note.set(
            (note + "　" if note else "") + "DMA 是 INTERNAL 的子集，不可与 INTERNAL 相加；百分比按各自总量计算。"
        )

        for item in self.runtime_tree.get_children():
            self.runtime_tree.delete(item)
        rows = []
        if self.model.mem_info_stack_free is not None:
            fresh_text, fresh_tag = self._fresh_cell(self.model.mem_info_stack_updated_at, "sys")
            rows.append(
                (
                    (
                        "mem_info 栈余量",
                        format_bytes(self.model.mem_info_stack_free),
                        self._fmt_time(self.model.mem_info_stack_updated_at),
                        fresh_text,
                    ),
                    fresh_tag,
                )
            )
        for task, free in sorted(self.model.stacks.items()):
            updated_at = self.model.stack_updated_at.get(task)
            fresh_text, fresh_tag = self._fresh_cell(updated_at, "stack")
            rows.append(
                (
                    (
                        task + " 栈余量",
                        format_bytes(free),
                        self._fmt_time(updated_at),
                        fresh_text,
                    ),
                    fresh_tag,
                )
            )
        http_updated_at = self.model.map_http_updated_at
        fresh_text, fresh_tag = self._fresh_cell(http_updated_at, "map")
        rows.append(
            (
                (
                    "地图 HTTP 配额使用量",
                    MISSING_TEXT if self.model.map_http_used is None else str(self.model.map_http_used),
                    self._fmt_time(http_updated_at),
                    fresh_text,
                ),
                fresh_tag,
            )
        )
        cruise = self.model.cruise
        cruise_updated_at = self.model.cruise_updated_at
        fresh_text, fresh_tag = self._fresh_cell(cruise_updated_at, "cruise")
        rows.append(
            (
                (
                    "瓦片 / 缓存",
                    (
                        "{} 槽，待写 {}，hold={} blocked={} guard={}".format(
                            cruise["tiles"],
                            cruise["pending"],
                            cruise["hold"],
                            cruise["blocked"],
                            cruise["guard"],
                        )
                        if cruise
                        else MISSING_TEXT
                    ),
                    self._fmt_time(cruise_updated_at),
                    fresh_text,
                ),
                fresh_tag,
            )
        )
        rows.append(
            (
                (
                    "瓦片 PSRAM",
                    (
                        "空闲 {}，最大连续块 {}".format(
                            format_bytes(cruise["psram_free"]), format_bytes(cruise["largest"])
                        )
                        if cruise
                        else MISSING_TEXT
                    ),
                    self._fmt_time(cruise_updated_at),
                    fresh_text,
                ),
                fresh_tag,
            )
        )
        if cruise:
            rows.append(
                (
                    (
                        "瓦片内存",
                        "{}（{}）".format(
                            format_bytes(cruise["tile_bytes"]),
                            cruise["tiles"],
                        ),
                        self._fmt_time(cruise_updated_at),
                        fresh_text,
                    ),
                    fresh_tag,
                )
            )
            rows.append(
                (
                    (
                        "待写 TF 内存",
                        "{}（{} 项）".format(
                            format_bytes(cruise["pending_bytes"]),
                            cruise["pending"],
                        ),
                        self._fmt_time(cruise_updated_at),
                        fresh_text,
                    ),
                    fresh_tag,
                )
            )
        for values, tag in rows:
            self.runtime_tree.insert("", "end", values=values, tags=(tag,))

        self.render_diag()

    def render_diag(self):
        for item in self.diag_tree.get_children():
            self.diag_tree.delete(item)
        diag_rows = []

        sys_updated = self.model.diag_sys_at
        sys_fresh, sys_tag = self._fresh_cell(sys_updated, "sys")
        sys_time = self._fmt_time(sys_updated)
        sys_data = self.model.diag_sys or {}

        def sys_row(label, value, tag=None):
            diag_rows.append(
                (
                    (label, value, sys_time, sys_fresh),
                    tag or sys_tag,
                )
            )

        if sys_data:
            sys_row(
                "内部 RAM",
                "空闲 {} / 最大块 {} / 最低 {}".format(
                    format_bytes(sys_data.get("int_free")),
                    format_bytes(sys_data.get("int_largest")),
                    format_bytes(sys_data.get("int_min")),
                ),
            )
            sys_row("DMA 空闲", format_bytes(sys_data.get("dma_free")))
            sys_row(
                "PSRAM",
                "空闲 {} / 最大块 {} / 最低 {}".format(
                    format_bytes(sys_data.get("psram_free")),
                    format_bytes(sys_data.get("psram_largest")),
                    format_bytes(sys_data.get("psram_min")),
                ),
            )
            link_state = sys_data.get("wifi_link")
            rssi = sys_data.get("rssi")
            sys_row(
                "Wi-Fi 链路",
                "状态 {} / RSSI {} dBm".format(
                    "暂无数据" if link_state is None else link_state,
                    "未连接" if rssi in (None, -127) else rssi,
                ),
            )
            sys_row(
                "C6 协处理器",
                "芯片 {} / 固件 {} / 数据{}".format(
                    sys_data.get("c6_chip", "?"),
                    (
                        "{}.{}.{}".format(
                            sys_data.get("c6_fw_major", "?"),
                            sys_data.get("c6_fw_minor", "?"),
                            sys_data.get("c6_fw_patch", "?"),
                        )
                        if "c6_fw_major" in sys_data
                        else sys_data.get("c6_fw", "?")
                    ),
                    "有效" if sys_data.get("c6_valid") in (1, True) else "缺失",
                ),
            )
            uptime = sys_data.get("uptime_ms")
            if isinstance(uptime, (int, float)):
                sys_row("运行时长", self._format_uptime(uptime / 1000.0))
            else:
                sys_row("运行时长", MISSING_TEXT)
            sys_row("复位原因", str(sys_data.get("rst", MISSING_TEXT)))
            sys_row("系统诊断阶段", str(sys_data.get("_stage", "-")))
        else:
            sys_row("内部 RAM", MISSING_TEXT)
            sys_row("DMA 空闲", MISSING_TEXT)
            sys_row("PSRAM", MISSING_TEXT)
            sys_row("Wi-Fi 链路", MISSING_TEXT)
            sys_row("C6 协处理器", MISSING_TEXT)
            sys_row("运行时长", MISSING_TEXT)
            sys_row("复位原因", MISSING_TEXT)

        cpu_updated = self.model.diag_cpu_at
        cpu_fresh, cpu_tag = self._fresh_cell(cpu_updated, "cpu")
        cpu_time = self._fmt_time(cpu_updated)

        def cpu_row(label, value, tag=None):
            diag_rows.append(((label, value, cpu_time, cpu_fresh), tag or cpu_tag))

        cpu = self.model.diag_cpu or {}
        if cpu:
            idle = cpu.get("idle_pct")
            cpu_row("CPU 空闲率", "暂无数据" if idle is None else "{}%".format(idle))
            cpu_row("任务数量", str(cpu.get("task_count", "暂无数据")))
            for key in ("top1", "top2", "top3"):
                if key in cpu:
                    cpu_row("占用最高任务 " + key[-1], str(cpu[key]))
            stack_min = cpu.get("stk_min")
            if isinstance(stack_min, str) and ":" in stack_min:
                task_name, _, remain = stack_min.partition(":")
                try:
                    stack_text = "{}（{}）".format(task_name, format_bytes(int(remain)))
                except ValueError:
                    stack_text = stack_min
                cpu_row("最低栈余量", stack_text)
            else:
                cpu_row("最低栈余量", "暂无数据" if stack_min is None else str(stack_min))
        else:
            cpu_row("CPU 空闲率", MISSING_TEXT)
            cpu_row("任务数量", MISSING_TEXT)
            cpu_row("最低栈余量", MISSING_TEXT)

        map_updated = self.model.diag_map_at
        map_fresh, map_tag = self._fresh_cell(map_updated, "map")
        map_time = self._fmt_time(map_updated)
        map_data = self.model.diag_map or {}
        if map_data:
            diag_rows.append(
                (
                    (
                        "地图缓存释放",
                        "动作 {} / 释放 {}".format(
                            map_data.get("action", "?"),
                            format_bytes(map_data.get("freed_bytes")),
                        ),
                        map_time,
                        map_fresh,
                    ),
                    map_tag,
                )
            )
        diag_rows.append(
            (
                (
                    "内存分配失败",
                    "{} 次".format(self.model.mem_failure_count)
                    if self.model.mem_failure_count
                    else "无记录",
                    self._fmt_time(self.model.mem_failures[-1]["at"])
                    if self.model.mem_failures
                    else MISSING_TEXT,
                    "正常" if not self.offline_mode else "离线日志",
                ),
                "error" if self.model.mem_failure_count else "normal",
            )
        )
        for values, tag in diag_rows:
            self.diag_tree.insert("", "end", values=values, tags=(tag,))

        for item in self.stage_tree.get_children():
            self.stage_tree.delete(item)
        for tag in sorted(self.model.stages):
            summary = self.model.stage_summary(tag)
            if not summary:
                continue
            self.stage_tree.insert(
                "",
                "end",
                values=(
                    tag,
                    summary.get("app", "-"),
                    summary["count"],
                    self._fmt_ms(summary["last_us"]),
                    self._fmt_ms(summary["avg_us"]),
                    self._fmt_ms(summary["max_us"]),
                    self._fmt_time(summary["updated_at"]),
                ),
            )

        for item in self.app_tree.get_children():
            self.app_tree.delete(item)
        for entry in list(self.model.app_events)[-60:]:
            self.app_tree.insert(
                "",
                "end",
                values=(
                    entry["at"].strftime("%H:%M:%S"),
                    entry["name"],
                    entry["action"],
                    self._fmt_ms(entry["us"]),
                    entry.get("id"),
                ),
            )

    def _format_uptime(self, seconds):
        total = int(seconds)
        hours, remainder = divmod(total, 3600)
        minutes, secs = divmod(remainder, 60)
        return "{} 时 {} 分 {} 秒".format(hours, minutes, secs)

    def draw_chart(self):
        canvas = self.chart
        canvas.delete("all")
        width = max(canvas.winfo_width(), 100)
        height = max(canvas.winfo_height(), 100)
        left, right, top, bottom = 55, width - 18, 22, height - 33
        if right <= left or bottom <= top:
            return

        for percent in (0, 25, 50, 75, 100):
            y = bottom - (bottom - top) * percent / 100
            canvas.create_line(left, y, right, y, fill="#233047")
            canvas.create_text(left - 8, y, text=str(percent), fill="#64748b", anchor="e")
        canvas.create_text(8, 8, text="空闲 %", fill="#94a3b8", anchor="nw")

        colors = {"INTERNAL": "#38bdf8", "DMA": "#fbbf24", "PSRAM": "#4ade80"}
        legend_x = left + 10
        for name in POOL_NAMES:
            canvas.create_line(legend_x, top - 7, legend_x + 18, top - 7, fill=colors[name], width=2)
            canvas.create_text(legend_x + 23, top - 7, text=name, fill=colors[name], anchor="w")
            legend_x += 115

        history = list(self.model.history)
        dated_history = [item for item in history if item[1] is not None]
        if len(dated_history) < 2:
            canvas.create_text(
                (left + right) / 2,
                (top + bottom) / 2,
                text="等待至少两组周期内存日志",
                fill="#64748b",
            )
            return

        start_time = dated_history[0][0]
        end_time = dated_history[-1][0]
        span_seconds = max((end_time - start_time).total_seconds(), 1.0)
        for name in POOL_NAMES:
            previous_was_break = True
            line_points = []
            for received_at, values in history:
                if values is None:
                    if len(line_points) >= 4:
                        canvas.create_line(*line_points, fill=colors[name], width=2, smooth=False)
                    line_points = []
                    previous_was_break = True
                    continue
                free = values.get(name)
                total = self.model.pools.get(name, {}).get("total")
                if free is None or not total:
                    previous_was_break = True
                    continue
                elapsed = (received_at - start_time).total_seconds()
                x = left + (right - left) * max(0.0, min(1.0, elapsed / span_seconds))
                y = bottom - (bottom - top) * max(0.0, min(1.0, free / total))
                if previous_was_break:
                    line_points = [x, y]
                    previous_was_break = False
                else:
                    line_points.extend((x, y))
            if len(line_points) >= 4:
                canvas.create_line(*line_points, fill=colors[name], width=2, smooth=False)

    def append_break_markers(self):
        breaks = list(self.model.capture_breaks)
        if self.offline_mode or len(breaks) <= self._shown_breaks:
            self._shown_breaks = len(breaks)
            return
        new_breaks = breaks[self._shown_breaks:]
        self._shown_breaks = len(breaks)
        self.log_text.configure(state="normal")
        for timestamp, reason in new_breaks:
            self.log_text.insert(
                "end",
                "—— 采样断点：{}（{}）——\n".format(reason, timestamp.strftime("%H:%M:%S")),
                "断点",
            )
        self.log_text.see("end")
        self.log_text.configure(state="disabled")
        self.break_text.set("采样断点：{} 处".format(len(breaks)))

    def render_events(self):
        self._displayed_filter = self.event_filter.get()
        if self.offline_mode:
            self.render_offline()
            return
        events = list(self.model.events)
        if self.event_filter.get() == "仅警告与错误":
            events = [event for event in events if event[1] in ("警告", "错误")]
        self.log_text.configure(state="normal")
        self.log_text.delete("1.0", "end")
        for timestamp, severity, line in events:
            prefix = timestamp.strftime("%H:%M:%S") + " [" + severity + "] "
            self.log_text.insert("end", prefix + line + "\n", severity)
        self.log_text.see("end")
        self.log_text.configure(state="disabled")
        self.log_count.configure(
            text="显示 {} 条 / 保留最多 {} 条".format(len(events), self.model.events.maxlen)
        )

    def append_events(self, events):
        if self.event_filter.get() != self._displayed_filter:
            self.render_events()
            return
        if self.offline_mode:
            return
        visible = 0
        self.log_text.configure(state="normal")
        for timestamp, severity, line in events:
            if self.event_filter.get() == "仅警告与错误" and severity not in ("警告", "错误"):
                continue
            prefix = timestamp.strftime("%H:%M:%S") + " [" + severity + "] "
            self.log_text.insert("end", prefix + line + "\n", severity)
            visible += 1
        if visible:
            line_count = self.log_text.get("1.0", "end-1c").count("\n")
            excess = line_count - self.model.events.maxlen
            if excess > 0:
                self.log_text.delete("1.0", "{}.0".format(excess + 1))
            self.log_text.see("end")
        self.log_text.configure(state="disabled")
        self.log_count.configure(
            text="显示最多 {} 条 / 保留最多 {} 条".format(
                self.model.events.maxlen, self.model.events.maxlen
            )
        )

    def clear_events(self):
        self.model.events.clear()
        self.render_events()

    def _on_filter_changed(self):
        self.render_events()

    # ---------- 离线复盘 ----------
    def open_log(self):
        if self.connected or self.connecting:
            messagebox.showinfo("离线复盘", "请先断开串口，再打开已保存日志进行复盘。", parent=self.root)
            return
        path = filedialog.askopenfilename(
            title="选择已保存的串口日志",
            filetypes=(("串口日志", "*.log"), ("所有文件", "*.*")),
            parent=self.root,
        )
        if not path:
            return
        self.offline_label.configure(text="正在读取 {} ...".format(Path(path).name))

        def worker():
            try:
                model, lines = load_log_file(path)
            except (OSError, ValueError) as exc:
                self.control_messages.put(("offline_error", "{}: {}".format(type(exc).__name__, exc)))
                return
            self.control_messages.put(("offline_ready", model, lines, path))

        threading.Thread(target=worker, name="p4-log-loader", daemon=True).start()

    def _apply_offline(self, model, lines, path):
        self.offline_mode = True
        self.offline_lines = lines
        self.offline_path = path
        self.model = model
        self._shown_breaks = len(model.capture_breaks)
        self.offline_start.set("1")
        self.offline_end.set(str(max(1, len(lines))))
        self.offline_bar.pack(fill="x", pady=(0, 5), before=self.log_text.master)
        self.offline_label.configure(
            text="{}（{} 行）".format(Path(path).name, len(lines))
        )
        self.connection_text.set("离线复盘：{}".format(Path(path).name))
        self.render_offline()
        self.render_status()
        self.draw_chart()

    def render_offline(self):
        if not self.offline_mode:
            return
        try:
            start = max(1, int(self.offline_start.get()))
        except ValueError:
            start = 1
        try:
            end = min(len(self.offline_lines), int(self.offline_end.get()))
        except ValueError:
            end = len(self.offline_lines)
        if end < start:
            start, end = end, start
        only_problems = self.event_filter.get() == "仅警告与错误"
        self.log_text.configure(state="normal")
        self.log_text.delete("1.0", "end")
        shown = 0
        for index in range(start - 1, end):
            line = self.offline_lines[index]
            severity = classify_line(line)
            if only_problems and severity not in ("警告", "错误"):
                continue
            prefix = "L{} [{}] ".format(index + 1, severity)
            self.log_text.insert("end", prefix + line + "\n", severity)
            shown += 1
        self.log_text.configure(state="disabled")
        self.log_count.configure(
            text="离线 {} 行（第 {}–{} 行，显示 {} 行）".format(
                len(self.offline_lines), start, end, shown
            )
        )

    def export_problem_range(self):
        if not self.offline_mode:
            messagebox.showinfo("导出问题区间", "请先打开一个日志文件进入离线复盘。", parent=self.root)
            return
        try:
            start = max(1, int(self.offline_start.get()))
            end = min(len(self.offline_lines), int(self.offline_end.get()))
        except ValueError:
            messagebox.showerror("导出问题区间", "起始行和结束行必须是整数。", parent=self.root)
            return
        if end < start:
            start, end = end, start
        selected = []
        for index in range(start - 1, end):
            if classify_line(self.offline_lines[index]) in ("警告", "错误"):
                selected.append(index)
        if not selected:
            messagebox.showinfo("导出问题区间", "所选区间内没有警告或错误行。", parent=self.root)
            return
        keep = set()
        for index in selected:
            keep.update(range(max(start - 1, index - 2), min(end, index + 3)))
        default_name = "p4-problem-{}-{}-{}.log".format(
            Path(self.offline_path).stem,
            start,
            end,
        )
        target = filedialog.asksaveasfilename(
            title="导出问题区间",
            initialfile=default_name,
            defaultextension=".log",
            filetypes=(("串口日志", "*.log"), ("所有文件", "*.*")),
            parent=self.root,
        )
        if not target:
            return
        try:
            with open(target, "w", encoding="utf-8") as handle:
                for index in sorted(keep):
                    handle.write(
                        "L{} [{}] {}\n".format(
                            index + 1, classify_line(self.offline_lines[index]), self.offline_lines[index]
                        )
                    )
        except OSError as exc:
            messagebox.showerror("导出问题区间", "写入失败：{}".format(exc), parent=self.root)
            return
        messagebox.showinfo(
            "导出问题区间",
            "已导出 {} 行到\n{}".format(len(keep), target),
            parent=self.root,
        )

    def exit_offline(self, silent=False):
        if not self.offline_mode:
            return
        self.offline_mode = False
        self.offline_lines = []
        self.offline_path = None
        self.offline_bar.pack_forget()
        self.model = MonitorModel()
        self._shown_breaks = 0
        self.render_events()
        self.render_status()
        self.draw_chart()
        if not silent:
            self.connection_text.set("未连接")

    def close(self):
        self.closing = True
        self.auto_connect = False
        self._cancel_auto_retry()
        if self.stop_event:
            self.stop_event.set()
            self.connection_text.set("正在释放 COM 端口...")
            self._wait_for_reader()
        else:
            self.root.destroy()

    def _wait_for_reader(self):
        if self.reader and self.reader.is_alive():
            self.root.after(50, self._wait_for_reader)
        else:
            self.root.destroy()


def main():
    root = tk.Tk()
    P4MonitorApp(root)
    root.mainloop()


if __name__ == "__main__":
    main()
