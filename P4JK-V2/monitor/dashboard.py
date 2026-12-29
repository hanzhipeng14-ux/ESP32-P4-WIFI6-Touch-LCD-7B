"""Tk controls for the monitor. Read COM data on a worker thread."""
from collections import deque
import memory_details
import json
import queue
import sqlite3
import time
import tkinter as tk
from tkinter import ttk, messagebox

from live import Client, Store, STAGES, ports, display_summary, differences


COLORS = ("#5ee6a7","#6fbaff","#ffcd60","#ff857c","#cb9aff","#5fe3ee","#fb93d2","#dce9fa")
LABELS = ("CPU0","CPU1","RAM","DMA","PSRAM","Flash","LVGL FPS","屏幕 Hz")


def plot_values(s):
    values = [v/10 if v>=0 else None for v in s["cpu"]]
    for key in ("ram","dma","psram","flash"):
        used,total,_ = s[key]
        values.append(100*used/total if total else None)
    stats = display_summary([s])
    return values + (list(stats[:2]) if stats else [None,None])


def plot(graph, samples):
    graph.delete("all")
    if not samples:
        return
    values = [plot_values(s) for s in samples]
    w = max(300,graph.winfo_width())
    columns = 6 if w>=850 else 3
    top = 30 if columns==6 else 49
    height = max(150,graph.winfo_height())
    bottom = top + round((height-top-43)*.62)
    peak = max(70, max(v or 0 for row in values for v in row[6:]))
    for a,b,limit in ((top,bottom,100),(bottom+31,height-12,peak)):
        for t in (0,.5,1):
            y = b-t*(b-a)
            graph.create_line(33,y,w-8,y,fill="#36556c")
            graph.create_text(26,y,text=f"{t*limit:.0f}",fill="#a1b9cb",anchor="e")
    for i,(label,color) in enumerate(zip(LABELS,COLORS)):
        value = values[-1][i]
        unit = "%" if i<6 else ""
        text = "—" if value is None else f"{value:.1f}{unit}"
        x,y = (9+i%columns*w/columns,13+19*(i//columns)) if i<6 else (9+(i-6)*w/2,bottom+16)
        graph.create_text(x,y,text=f"{label} {text}",fill=color,anchor="w",font=("Segoe UI",-min(15,max(10,w//columns//9)),"bold"))
        a,b,limit = (top,bottom,100) if i<6 else (bottom+31,height-12,peak)
        points = []
        def segment():
            if len(points)>2:
                graph.create_line(*points,fill=color,width=2,dash=(5,3) if i in (3,5,7) else ())
            if points:
                px,py = points[-2:]
                graph.create_oval(px-2,py-2,px+2,py+2,fill=color,outline="")
            points.clear()
        for j,row in enumerate(values):
            if row[i] is None:
                segment()
            else:
                age = (samples[-1]["uptime"]-samples[j]["uptime"])/1e6
                if 0 <= age <= 90:
                    points.extend([33+(w-42)*(90-age)/90,b-row[i]*(b-a)/limit])
        segment()
    for j in range(1,len(samples)):
        jump = samples[j]["uptime"] - samples[j-1]["uptime"]
        if jump > 3000000 or samples[j]["seq"] != samples[j-1]["seq"]+1:
            age = (samples[-1]["uptime"]-samples[j]["uptime"])/1e6
            if 0 <= age <= 90:
                x = 33+(w-42)*(90-age)/90
                graph.create_line(x,top,x,height-12,fill="#c56b6b",dash=(2,3))


def fmt(v):
    return "—" if v is None else f"{v:.2f}"


def buffer_label(stats):
    return "未采集" if not stats or stats[7]<0 else f"{'PSRAM' if stats[7] else 'RAM'} {stats[6]/1024:g} KiB"


def boot_cpu_lines(db,device,image,boot):
    records = db.execute("""SELECT origin,payload FROM boot_cpu
        WHERE device=? AND image=? AND reporter=? ORDER BY origin=reporter,origin,idx""",
        (device,image,boot))
    lines = []
    previous = None
    for origin,payload in records:
        point = json.loads(payload)
        if previous is None or previous["origin"] != origin:
            previous = None
            lines.append(("本次启动 " if origin == boot else "上次启动补传 ")+origin+
                         "    CPU0 / CPU1    增量按相邻测量计算")
        prefix = f"#{point['idx']+1}  {point['us']/1e6:.3f} 秒"
        if previous is None or previous["idx"]+1 != point["idx"] or point["us"] <= previous["us"]:
            lines.append(prefix+("    起点" if not point["idx"] else "    前一条缺失或时间异常"))
        else:
            def pair(field,bit):
                values = []
                for core in range(2):
                    valid = not bit or previous["mask"] & point["mask"] & (bit << core)
                    delta = (point[field][core]-previous[field][core]) & 0xffffffff
                    values.append(str(delta) if valid else "缺测")
                return " / ".join(values)
            lines.append(prefix+f"    Tick {pair('ticks',1)}    空闲循环 {pair('visits',4)}"
                         f"    空闲计时 μs {pair('idle',0)}")
        if "irq" in point:
            irq = point["irq"]
            lines.append(f"    SYSTIMER 配置 {irq[0]:08X}  锁存低位 {irq[1]:08X}  "
                         f"Alarm1 配置/目标 {irq[2]:08X}/{irq[3]:08X}  "
                         f"使能/原始/状态 {irq[4]:X}/{irq[5]:X}/{irq[6]:X}  "
                         f"路由 {irq[7]:X}  空闲保护 {irq[8]}")
            for i,label in enumerate(("允许等待前","下次空闲")):
                if i>=irq[9]:
                    lines.append(f"    CPU1 {label} 未采到")
                    continue
                cycle,route,ctl,threshold,status = irq[10+i*5:15+i*5]
                control = f"{ctl:08X}" if (route & 63)<32 else "未读"
                lines.append(f"    CPU1 {label} 周期 {cycle}  路由 {route:X}  CLIC {control}  "
                             f"阈值 {threshold:08X}  mstatus {status:08X}")
        previous = point
    return lines or ["无启动双核诊断数据（旧固件、未收到或未保留）"]


def fault_window(root, db):
    win = tk.Toplevel(root)
    win.title("故障记录 · PC 本地时间")
    bar = ttk.Frame(win, padding=8)
    bar.pack(fill="x")
    device = ttk.Combobox(bar, state="readonly", width=16)
    version = ttk.Combobox(bar, state="readonly", width=35)
    abnormal = tk.BooleanVar(win)
    for title, box in (("设备",device), ("固件 / 镜像",version)):
        ttk.Label(bar,text=title).pack(side="left")
        box.pack(side="left",padx=5)
    columns = (("接收时间",160),("设备 / 候选",125),("固件 / 候选",140),("事件",70),
               ("原因",165),("核心",60),("采样秒",85),("启动归属",110))
    detail = tk.StringVar(win)
    ttk.Label(win,textvariable=detail,justify="left",padding=10).pack(side="bottom",fill="x")
    table = ttk.Treeview(win, columns=list(range(len(columns))), show="headings",
                         height=13, selectmode="browse")
    for i,(title,width) in enumerate(columns):
        table.heading(i,text=title)
        table.column(i,width=width,anchor="center")
    scroll = ttk.Scrollbar(win,command=table.yview)
    table.configure(yscrollcommand=scroll.set)
    scroll.pack(side="right",fill="y")
    table.pack(fill="both",expand=True)
    rows = {}
    offset = 0
    kinds = {"reset": "启动", "panic": "崩溃", "wdt": "看门狗告警", "alloc": "分配失败"}

    def describe(*_):
        row = rows.get(table.focus())
        if row is None:
            return
        lines = [f"启动编号 {row['boot'] or '未知'}    镜像 {row['image'] or '未知'}"]
        if row["kind"] == "reset":
            lines.append("本次启动报告的复位原因。接收时间为首次收到该启动采样的时间。")
            lines.extend(boot_cpu_lines(db,row["device"],row["image"],row["boot"]))
        else:
            lines = [f"启动归属{'已知' if row['boot'] else '未知'}    事件编号 " +
                     (row["event_id"] or f"旧记录 #{row['rowid']}")]
            if row["detail"]:
                lines.append(row["detail"])
            lines.append(row["registers"] or "未收到故障核心寄存器")
            if row["snapshot"]:
                s = json.loads(row["snapshot"])
                lines.append(f"候选采样（未确认同次启动）    {s['device']} / {s['boot']}    {s['firmware']} / {s['image']}")
                cpu = ["缺测" if v < 0 else f"{v/10:.1f}%" for v in s["cpu"]]
                lines.append(f"最近采样 #{s['seq']}    CPU0 {cpu[0]}    CPU1 {cpu[1]}    " +
                             "    ".join(f"{k.upper()} {s[k][0]:,} B" for k in ("ram","dma","psram")))
                perf = display_summary([s])
                if perf:
                    hz = "缺测" if perf[1] is None else f"{perf[1]:.1f} Hz"
                    lines.append(f"LVGL {perf[0]:.1f} FPS    屏幕 {hz}    慢帧 {perf[5]}")
                else:
                    lines.append("显示指标缺测")
            else:
                lines.append("无有效候选采样，设备及运行时长未知。")
            if row["link_boot"]:
                lines.append(f"随后异常复位启动 {row['link_boot']}（后验关联，仅表示时间相近的异常启动）")
        detail.set("\n".join(lines))

    def refresh(*_, delta=0):
        nonlocal offset
        offset = max(0,offset+delta) if delta else 0
        source = """WITH history AS (
            SELECT rowid AS entry,k.*,
              coalesce(k.device,json_extract(k.snapshot,'$.device')) AS source_device,
              coalesce(k.firmware,json_extract(k.snapshot,'$.firmware')) AS source_version,
              coalesce(k.image,json_extract(k.snapshot,'$.image')) AS source_image
            FROM faults k) """
        for box,expr,missing in ((device,"source_device","未知"),
                                 (version,"source_version || ' / ' || source_image","未知")):
            options = ["全部"] + [r[0] for r in db.execute(
                source + f"SELECT DISTINCT {expr} FROM history WHERE {expr} IS NOT NULL ORDER BY 1")]
            if db.execute(source + f"SELECT 1 FROM history WHERE {expr} IS NULL").fetchone():
                options.append(missing)
            box.configure(values=options)
            if box.get() not in options:
                box.current(0)
        result = list(db.execute(source + """SELECT entry AS rowid,* FROM history WHERE
            (?='全部' OR coalesce(source_device,'未知')=?)
            AND (?='全部' OR coalesce(source_version,'未知') || ' / ' || coalesce(source_image,'未知')=?)
            AND abnormal>=? ORDER BY received DESC,entry DESC LIMIT 101 OFFSET ?""",
            (device.get(),device.get(),version.get(),version.get(),int(abnormal.get()),offset)))
        older.configure(state="normal" if len(result)>100 else "disabled")
        newer.configure(state="normal" if offset else "disabled")
        rows.clear()
        table.delete(*table.get_children())
        detail.set("暂无匹配记录")
        for row in result[:100]:
            key = str(row["rowid"])
            rows[key] = row
            stamp = time.strftime("%Y-%m-%d %H:%M:%S",time.localtime(row["received"]/1e9))
            uptime = json.loads(row["snapshot"])["uptime"]/1e6 if row["snapshot"] else None
            if row["kind"] == "reset":
                status = "启动上报"
            elif row["link_boot"]:
                status = "后续启动关联"
            elif row["boot"]:
                status = "启动已知"
            else:
                status = "未知·有候选" if row["snapshot"] else "未知"
            table.insert("", "end", iid=key, values=(stamp,row["source_device"] or "未知",
                row["source_version"] or "未知",kinds.get(row["kind"],"事件"),
                row["reason"],"—" if row["core"] is None else f"CPU{row['core']}",
                "—" if uptime is None else f"{uptime:.3f}",status))
        if rows:
            first = next(iter(rows))
            table.focus(first)
            table.selection_set(first)
            describe()

    table.bind("<<TreeviewSelect>>",describe)
    for box in (device,version):
        box.bind("<<ComboboxSelected>>",refresh)
    ttk.Checkbutton(bar,text="仅异常",variable=abnormal,command=refresh).pack(side="left")
    ttk.Button(bar,text="刷新",width=6,command=refresh).pack(side="left")
    newer = ttk.Button(bar,text="上页",width=6,command=lambda:refresh(delta=-100))
    older = ttk.Button(bar,text="下页",width=6,command=lambda:refresh(delta=100))
    newer.pack(side="left")
    older.pack(side="left")
    refresh()
    return win


def baseline_window(root,db,device,progress,legacy):
    win = tk.Toplevel(root)
    win.title("版本对比 · 纯净系统基准")
    win.geometry("1120x720")
    bar = ttk.Frame(win,padding=8)
    bar.pack(fill="x")
    devices = ttk.Combobox(bar,state="readonly",width=17)
    profiles = ttk.Combobox(bar,state="readonly",width=55)
    ttk.Label(bar,text="设备").pack(side="left")
    devices.pack(side="left",padx=5)
    devices.set(device or "")
    ttk.Button(bar,text="历史采样（含旧版）",command=legacy).pack(side="right")
    ttk.Button(bar,text="刷新",command=lambda:refresh()).pack(side="right")
    profiles.pack(side="left",padx=5,fill="x",expand=True)
    ttk.Label(win,textvariable=progress,padding=(10,3)).pack(anchor="w")
    note = tk.StringVar(win)
    ttk.Label(win,textvariable=note,padding=(10,3)).pack(anchor="w")

    def grid(parent,labels,widths,height):
        frame = ttk.Frame(parent)
        frame.pack(fill="both",expand=True,padx=8,pady=4)
        table = ttk.Treeview(frame,columns=labels,show="headings",height=height)
        for label,width in zip(labels,widths):
            table.heading(label,text=label)
            table.column(label,width=width,minwidth=width,anchor="center")
        scroll = ttk.Scrollbar(frame,command=table.yview)
        across = ttk.Scrollbar(frame,orient="horizontal",command=table.xview)
        table.configure(yscrollcommand=scroll.set,xscrollcommand=across.set)
        across.pack(side="bottom",fill="x")
        scroll.pack(side="right",fill="y")
        table.pack(fill="both",expand=True)
        return table

    history_grid = grid(win,("归档时间","固件 / Git 标识","镜像","启动编号","采样序号","跨度 s"),
                        (165,190,164,164,135,80),4)
    book = ttk.Notebook(win)
    book.pack(fill="both",expand=True,padx=8,pady=4)
    resources,tasks = ttk.Frame(book),ttk.Frame(book)
    book.add(resources,text="系统资源")
    book.add(tasks,text="任务变化")
    metrics = grid(resources,("指标","旧值","新值","新减旧","相对变化","单位"),
                   (210,140,140,140,135,100),14)
    ttk.Label(resources,text="DMA 已包含在 RAM 中。百分比差值用百分点。空闲量和最大连续块取窗口内采样最小值。").pack(anchor="w")
    task_note = tk.StringVar(win)
    ttk.Label(tasks,textvariable=task_note).pack(anchor="w")
    task_grid = grid(tasks,("任务","状态","堆 B","RAM B","DMA B","PSRAM B","栈最低余 B","CPU %"),
                     (145,85,190,165,165,190,135,120),12)
    entries = {}
    def number(value):
        if value is None:
            return "缺测"
        return f"{value:,.2f}" if isinstance(value,float) else f"{value:,}"

    def compare(*_):
        metrics.delete(*metrics.get_children())
        task_grid.delete(*task_grid.get_children())
        task_note.set("")
        selected = [entries[k] for k in history_grid.selection() if k in entries]
        if not selected or len(selected)>2:
            note.set("请选择一条基准，或按 Ctrl 选两条同条件记录。" if entries else
                     "暂无正式基准。旧版条件未知，仍可查看历史采样。")
            return
        selected.sort(key=lambda r:r["received"],reverse=True)
        new = selected[0]
        old = selected[1] if len(selected)==2 else next((r for r in entries.values()
            if r["received"]<new["received"] and r["image"]!=new["image"]),None)
        previous = "旧 "+old["image"] if old else "暂无同条件上一版"
        note.set(f"新 {new['image']}    {previous}    每组 30 条，按 Ctrl 可另选两条对比")
        changes = differences(json.loads(new["summary"]),json.loads(old["summary"]) if old else {})
        for name,(a,b,delta,pct,unit) in changes.items():
            change = "—" if delta is None else f"{delta:+,.2f}" + (" 个百分点" if unit=="%" else "")
            metrics.insert("","end",values=(name,number(a),number(b),change,
                           "—" if pct is None else f"{pct:+.2f}%",unit))
        before = memory_details.baseline_tasks(db,old)
        after = memory_details.baseline_tasks(db,new)
        if before is None and after is None:
            task_note.set("缺测。请在明细模式下采集基准，窗口内需有完整任务快照。")
            return
        task_note.set("旧 → 新，取各窗口最后一份完整快照。单侧缺测不判定增减，CPU 需要两份完整快照。")
        for name in sorted(set(before or {}) | set(after or {})):
            a,b = (before or {}).get(name),(after or {}).get(name)
            if any(group and name in group and group[name] is None for group in (before,after)):
                task_grid.insert("","end",values=(name,"重名"))
                continue
            status = "缺对照" if before is None or after is None else "新增" if not a else "消失" if not b else "保留"
            cells = [number(a[i] if a else None)+" → "+number(b[i] if b else None)
                     for i in (2,4,5,6,10,12)]
            task_grid.insert("","end",values=(name,status,*cells))

    def refresh(*_,latest=False):
        ids = [r[0] for r in db.execute("SELECT DISTINCT device FROM samples")]
        devices.configure(values=ids)
        if ids and devices.get() not in ids:
            devices.current(0)
        data = list(db.execute("SELECT * FROM baselines WHERE device=? ORDER BY received DESC",(devices.get(),)))
        labels = list(dict.fromkeys(r["label"] for r in data))
        profiles.configure(values=labels)
        if not labels:
            profiles.set("")
        elif latest or profiles.get() not in labels:
            profiles.current(0)
        entries.clear()
        history_grid.delete(*history_grid.get_children())
        for r in data:
            if r["label"]!=profiles.get():
                continue
            stamp = time.strftime("%Y-%m-%d %H:%M:%S",time.localtime(r["received"]/1e9))
            key = history_grid.insert("","end",values=(stamp,r["firmware"],r["image"],r["boot"],
                   f"{r['first_seq']}–{r['last_seq']}",f"{(r['end_us']-r['start_us'])/1e6:.2f}"))
            entries[key] = r
        if entries:
            history_grid.selection_set(next(iter(entries)))
        compare()

    def archived(*_):
        refresh(latest=True)

    devices.bind("<<ComboboxSelected>>",archived)
    profiles.bind("<<ComboboxSelected>>",refresh)
    history_grid.bind("<<TreeviewSelect>>",compare)
    win.bind("<<BaselineReady>>",archived)
    refresh()
    return win


def install(root, parent, history, path, on_events):
    store = Store(history)
    client = Client(path, type(history))
    session = None
    last = None
    received = 0
    breaks = 0
    samples = deque(maxlen=90)
    head = tk.Frame(parent, bg="#101f30")
    head.pack(fill="x", padx=18, pady=(10,5))
    tk.Label(head, text="P4 实时监控", bg="#101f30", fg="white",
             font=("Microsoft YaHei UI",14,"bold")).pack(side="left",padx=(0,14))
    address = ttk.Combobox(head, width=19)
    address.pack(side="left")
    saved = history.db.execute("SELECT value FROM monitor_settings WHERE name='port'").fetchone()
    address.set(saved[0] if saved else "COM6")
    address.configure(postcommand=lambda: address.configure(values=ports()))
    state = tk.StringVar(value="等待串口")
    tk.Label(head, textvariable=state,bg="#101f30",fg="#80e7ca",anchor="w").pack(side="right",padx=6)
    body = tk.Frame(parent,bg="#101f30")
    body.pack(fill="both",expand=True,padx=18)
    graph = tk.Canvas(body,width=300,height=1,bg="#17334b",highlightthickness=0)
    graph.bind("<Configure>",lambda _:plot(graph,samples))
    numbers = tk.StringVar(value="等待设备数据")
    readout = tk.Label(body,textvariable=numbers,width=54,justify="left",anchor="w",
                       font=("Consolas",-18,"bold"),bg="#17334b",fg="white",padx=10)
    readout.pack(side="right",fill="y")
    def fit_readout(event):
        size = min(23,max(12,int(event.width*.44/30)))
        readout.configure(font=("Consolas",-size,"bold"))
    body.bind("<Configure>",fit_readout)
    graph.pack(side="left",fill="both",expand=True,padx=(0,12))
    performance = tk.StringVar(value="等待显示性能采样")
    tk.Label(parent,textvariable=performance,bg="#101f30",fg="#e2ecf7",anchor="w").pack(fill="x",padx=18)
    details = tk.StringVar(value="CPU0 绿色   CPU1 蓝色   ·   内存单位 KiB   ·   DMA 已包含在 RAM 中")
    tk.Label(parent,textvariable=details,bg="#101f30",fg="#c5d7e6",anchor="w").pack(fill="x",padx=18,pady=(4,0))

    baseline_progress = tk.StringVar(root,value="等待实时采样")
    version_windows = set()
    def show_versions():
        win = baseline_window(root,history.db,session[0] if session else None,baseline_progress,legacy_versions)
        version_windows.add(win)
        win.bind("<Destroy>",lambda e: version_windows.discard(win) if e.widget is win else None,add="+")

    def legacy_versions():
        win = tk.Toplevel(root)
        win.title("历史采样 · 未按运行条件筛选")
        win.geometry("1130x550")
        ids = [r[0] for r in history.db.execute("SELECT DISTINCT device FROM samples")]
        select = ttk.Combobox(win,values=ids,state="readonly")
        select.pack(anchor="w",padx=12,pady=8)
        if ids:
            select.set(session[0] if session else ids[0])
        labels = ("固件 / 镜像","首次接收","样本","CPU0","CPU1","RAM","DMA","PSRAM","Flash")
        grid = ttk.Treeview(win,columns=labels,show="headings")
        for title,width in zip(labels,(245,150,60,90,90,95,95,110,110)):
            grid.heading(title,text=title)
            grid.column(title,width=width,anchor="center")
        grid.pack(fill="both",expand=True,padx=10)
        perf = ttk.Treeview(win,columns=("fw","buf","fps","hz","draw","flush","area","slow"),
                            show="headings",height=2)
        for key,title,width in zip(perf["columns"],("所选固件","实际绘制缓冲","FPS","屏幕 Hz","绘制 ms/帧","刷屏 ms/帧","面积 %","慢帧数"),
                                   (210,170,85,95,110,110,85,75)):
            perf.heading(key,text=title)
            perf.column(key,width=width,anchor="center")
        perf.pack(fill="x",padx=10,pady=5)
        note = tk.StringVar()
        ttk.Label(win,text="旧版条件未知。开机 30～90 秒内前 10 条，未区分负载，仅供参考。CPU 为百分比，存储为 KiB。").pack(pady=6)
        ttk.Label(win,textvariable=note).pack(pady=6)
        entries = {}
        def compare(*_):
            selected = grid.selection()
            perf.delete(*perf.get_children())
            for item in selected[:2]:
                r = entries[item]
                stats = r[5]
                cells = [fmt(x) for x in stats[:5]]+[stats[5]] if stats else ["—"]*6
                perf.insert("","end",values=(r[0],buffer_label(stats),*cells))
            if len(selected) != 2:
                note.set("按 Ctrl 选两个版本，查看新版本相对旧版本的变化")
                return
            new,old = sorted((entries[i] for i in selected), key=lambda x:x[2],reverse=True)
            changes = []
            for i,(a,b) in enumerate(zip(new[4],old[4])):
                value = "缺测" if a is None or b is None else f"{(a-b)/(1 if i<2 else 1024):+.2f}"
                changes.append(labels[i+3]+" "+value)
            if new[5] and old[5]:
                changes.append(f"FPS {new[5][0]-old[5][0]:+.2f}")
            note.set("新减旧    "+"    ".join(changes))
        def populate(*_):
            grid.delete(*grid.get_children())
            entries.clear()
            for row in store.versions(select.get(),with_display=True):
                fw,image,ts,n,values,_ = row
                cells = ["—" if v is None else f"{v/(1 if i<2 else 1024):.2f}" for i,v in enumerate(values)]
                item = grid.insert("", "end",values=(fw+" / "+image[:10],time.strftime("%Y-%m-%d %H:%M",time.localtime(ts/1e9)),n,*cells))
                entries[item] = row
            if entries:
                grid.selection_set(list(entries)[:2])
            compare()
        select.bind("<<ComboboxSelected>>",populate)
        grid.bind("<<TreeviewSelect>>",compare)
        populate()

    def startup():
        win = tk.Toplevel(root)
        win.title("开机内存记录 · KiB")
        choices = list(history.db.execute("""SELECT device,boot FROM startup
                    GROUP BY device,boot ORDER BY max(rowid) DESC"""))
        picker = ttk.Combobox(win,state="readonly",width=42,
                              values=[f"{d} / {b}" for d,b in choices])
        picker.pack(pady=5)
        labels = ("时间 s","阶段","RAM 已用","变化","DMA 已用","变化","PSRAM 已用","变化","RAM 最大","DMA 最大")
        table = ttk.Treeview(win,columns=list(range(len(labels))),show="headings",height=10)
        for i,title in enumerate(labels):
            table.heading(i,text=title)
            table.column(i,width=180 if i==1 else 96,anchor="center")
        table.pack(fill="both",expand=True)
        note = tk.StringVar()
        ttk.Label(win,textvariable=note).pack(pady=6)
        def refresh(*_):
            if not win.winfo_exists():
                return
            if not choices:
                note.set("暂无启动记录。收到设备数据后请重新打开。")
                return
            table.delete(*table.get_children())
            previous = None
            for row in history.db.execute("SELECT payload FROM startup WHERE device=? AND boot=? ORDER BY us",
                                          tuple(choices[picker.current()])):
                r = json.loads(row[0])
                cells = [f"{r['us']/1e6:.3f}",STAGES[r["stage"]]]
                for i,v in enumerate(r["used"]):
                    cells.extend([f"{v/1024:.2f}", "—" if previous is None else f"{(v-previous[i])/1024:+.2f}"])
                previous = r["used"]
                cells.extend(f"{n/1024:.2f}" for n in r["largest"][:2])
                table.insert("","end",values=cells)
            note.set(f"已收到 {len(table.get_children())}/{len(STAGES)} 个阶段。变化相对上一条，未联网时无首次 IP 记录。")
        if choices:
            picker.current(0)
        picker.bind("<<ComboboxSelected>>",refresh)
        ttk.Button(win,text="刷新",command=refresh).pack(pady=4)
        refresh()

    def start():
        if not address.get().strip():
            return messagebox.showinfo("连接设备","请先选择或输入 COM 端口")
        try:
            client.start(address.get())
        except ValueError as error:
            return messagebox.showerror("无法连接", str(error))
        connect_btn.configure(state="disabled")
        address.configure(state="disabled")
        state.set("连接中")

    def disconnect():
        nonlocal received
        received = 0
        client.cancel.set()
        baseline_progress.set("已断开，未完成的基准将在重连后重新采集")
        state.set("已断开，保留上次读数")

    connect_btn = ttk.Button(head,text="连接",command=start,width=6)
    connect_btn.pack(side="left",padx=5)
    ttk.Button(head,text="断开",command=disconnect,width=6).pack(side="left")
    ttk.Button(head,text="版本对比",command=show_versions).pack(side="left",padx=5)

    windows = set()
    def open_details():
        win = memory_details.open_window(root, history.db, lambda: session, STAGES, startup, show_versions)
        windows.add(win)
        client.details.set()
        def closed(event):
            if event.widget is win:
                windows.discard(win)
                if not windows:
                    client.details.clear()
        win.bind("<Destroy>",closed,add="+")
    ttk.Button(head, text="内存明细", command=open_details).pack(side="left", padx=5)
    ttk.Button(head,text="开机内存",command=startup).pack(side="left",padx=5)
    ttk.Button(head,text="故障记录",command=lambda:fault_window(root,history.db)).pack(side="left",padx=5)

    def draw(s,errors):
        nonlocal session,last,received,breaks
        key = s["device"],s["boot"]
        gap = s["seq"] - last["seq"] - 1 if session == key and last else 0
        stale = time.monotonic()-received>3
        if session != key or not received or stale or gap > 0:
            if samples:
                breaks += 1
            samples.clear()
        session = key
        received = time.monotonic()
        last = s
        samples.append(s)
        mode, flags, unavailable = s.get("monitor",(0,0,0))
        label = ("旧版","普通","明细")[mode]
        counts = sum(errors.values()) if isinstance(errors,dict) else errors
        state.set(f"{address.get().upper()} 在线 921600 · {label}" + (f"  无效记录 {counts} 条" if counts else ""))
        if unavailable:
            missing = store.missing_events(key,unavailable)
            if missing:
                state.set(state.get()+f" · {missing} 条操作已无法补发")
        if flags & 1:
            state.set(state.get()+" · 操作缓存申请失败")
        if flags & 2:
            state.set(state.get()+" · 明细缓存申请失败")
        if gap > 0:
            state.set(state.get() + f"  采样间隔 {gap} 个序号")
        if breaks:
            state.set(state.get() + f" · 趋势已分段 {breaks} 处")
        plot(graph,samples)
        stats = display_summary([s])
        if stats:
            performance.set(f"绘制 {fmt(stats[2])} ms/帧    刷屏调用及等待 {fmt(stats[3])} ms/帧    "
                            f"刷新面积 {fmt(stats[4])}%    慢帧 {stats[5]}    绘制缓冲 {buffer_label(stats)}")
        else:
            performance.set("当前固件未采集显示性能")
        lines = ["             Used / Total (KiB)     Usage     Largest"]
        for k in ("ram","dma","psram","flash"):
            used,total,extra = s[k]
            tail = f"{extra/1024:9.1f}" if k!="flash" else f"{extra/1048576:.0f} MiB chip"
            lines.append(f"{k.upper():6} {used/1024:9.1f} / {total/1024:8.1f}   {used/total:7.1%}   {tail}" if total else k.upper()+"   N/A")
        numbers.set("\n".join(lines))
        details.set(f"{s['device']}   ·   {s['firmware']}   ·   开机 {s['uptime']//1000000} 秒   ·   采样 #{s['seq']}   ·   DMA 属于 RAM，Flash 按应用分区计算")

    def poll():
        nonlocal received
        try:
            for _ in range(32):
                kind,value = client.notifications.get_nowait()
                if client.cancel.is_set() and kind != "stopped":
                    continue
                if kind=="address":
                    address.set(value)
                elif kind=="state":
                    state.set(value)
                    baseline_progress.set(value)
                    received = 0
                elif kind=="stopped":
                    baseline_progress.set("监控已停止，历史基准保留")
                    if client.cancel.is_set():
                        state.set("已断开，保留上次读数")
                    connect_btn.configure(state="normal")
                    address.configure(state="normal")
                    received = 0
                elif kind=="baseline":
                    text = "实时设备 "+(session[0] if session else "")+"    "+value
                    if text!=baseline_progress.get():
                        baseline_progress.set(text)
                        if value.endswith("已归档"):
                            for win in tuple(version_windows):
                                win.event_generate("<<BaselineReady>>")
                elif kind=="events":
                    on_events(*value)
                elif kind=="sample":
                    s,errors=value
                    changed = session != (s["device"],s["boot"])
                    draw(s,errors)
                    if changed:
                        on_events(*session)
        except queue.Empty:
            pass
        except sqlite3.Error as error:
            disconnect()
            messagebox.showerror("历史记录错误",str(error))
        if received and time.monotonic()-received>3:
            state.set("数据过期，等待重连")
            baseline_progress.set("采样中断，等待重新采集")
        root.after(150,poll)

    def shutdown():
        client.closing.set()
        client.cancel.set()
        # Give the worker a bounded chance to send OFF before Tk exits.
        if client.worker:
            client.worker.join(timeout=.6)
        root.destroy()
    root.protocol("WM_DELETE_WINDOW",shutdown)
    start()
    poll()
