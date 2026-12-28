"""Bounded COM snapshots. Keep incomplete batches separate from complete observations."""
import json
import re
import queue
import threading
import time
import uuid


def record_alloc(db, obj):
    count, size, caps = obj["fail"]
    if not count or not db.execute("SELECT 1 FROM sqlite_master WHERE type='table' AND name='faults'").fetchone():
        return
    row = db.execute("""SELECT rowid,reason FROM faults WHERE kind='alloc' AND device=? AND boot=?
        ORDER BY received DESC LIMIT 1""", (obj["device"], obj["boot"])).fetchone()
    old = 0
    if row and row[1]:
        match = re.search(r"(\d+) 次", row[1])
        old = int(match[1]) if match else 0
    if count <= old:
        return
    detail = f"累计 {count} 次 · 最近 {size} B / 0x{caps:x}"
    reason = f"分配失败 {count} 次"
    if row:
        db.execute("UPDATE faults SET received=?,reason=?,detail=? WHERE rowid=?",
                   (time.time_ns(), reason, detail, row[0]))
    else:
        db.execute("""INSERT INTO faults
            (event_id,device,boot,kind,received,reason,abnormal,detail)
            VALUES(?,?,?,?,?,?,1,?)""",
            (uuid.uuid4().hex, obj["device"], obj["boot"], "alloc", time.time_ns(), reason, detail))


def accept(db, obj):
    def valid(n, low=0, high=2**32-1):
        return type(n) is int and low <= n <= high

    if (set(obj) != set("v type device boot us total offset flags cost workspace fail rows".split())
            or not valid(obj["v"], 1, 1) or obj["type"] != "tasks"
            or not re.fullmatch("[0-9a-f]{12}", obj["device"])
            or not re.fullmatch("[0-9a-f]{16}", obj["boot"])
            or not valid(obj["us"], 1, 2**63-1) or not valid(obj["total"], 0, 48)
            or not valid(obj["offset"], 0, 47) or not valid(obj["flags"], 0, 15)
            or not valid(obj["cost"]) or not valid(obj["workspace"])
            or not isinstance(obj["fail"], list) or len(obj["fail"]) != 3
            or not all(valid(x) for x in obj["fail"])):
        raise ValueError("task header")
    rows, pos = obj["rows"], obj["offset"]
    if (not isinstance(rows, list) or len(rows) > 4 or pos + len(rows) > obj["total"]
            or (not rows and obj["total"])):
        raise ValueError("task range")
    for r in rows:
        if (not isinstance(r, list) or len(r) != 14 or not re.fullmatch(r"[\w.-]{0,15}", r[0], re.ASCII)
                or not valid(r[1]) or not valid(r[2], -1, 1) or not valid(r[3], 0, 5)
                or not all(valid(i) for i in r[4:7]) or not valid(r[7], 0, 1)
                or not all(valid(i, -1) for i in r[8:])):
            raise ValueError("task row")
    key = obj["device"], obj["boot"], obj["us"]
    with db:
        for old, in db.execute("SELECT payload FROM task_parts WHERE device=? AND boot=? AND us=?", key):
            part = json.loads(old)
            if part == obj:
                return
            start = part["offset"]
            if (any(part[k] != obj[k] for k in ("total","cost","flags","workspace","fail"))
                    or start == pos or start < pos + len(rows) and pos < start + len(part["rows"])):
                raise ValueError("conflicting task packet")
        db.execute("INSERT INTO task_parts VALUES(?,?,?,?,?)", (*key, pos, json.dumps(obj)))
        record_alloc(db, obj)


def accept_blocks(db, obj):
    if (set(obj) != set("v type device boot us total offset data".split())
            or type(obj["v"]) is not int or obj["v"] != 1 or obj["type"] != "blocks"
            or not re.fullmatch("[0-9a-f]{12}",obj["device"])
            or not re.fullmatch("[0-9a-f]{16}",obj["boot"])
            or type(obj["us"]) is not int or not 0 < obj["us"] < 2**63
            or type(obj["total"]) is not int or not 1 <= obj["total"] <= 2048
            or type(obj["offset"]) is not int or not 0 <= obj["offset"] < obj["total"]
            or not re.fullmatch("(?:[0-9a-f]{12}){1,60}",obj["data"])):
        raise ValueError("block header")
    key = obj["device"], obj["boot"], obj["us"]
    start,total,data = obj["offset"],obj["total"],obj["data"]
    if start % 60 or len(data)!=12*min(60,total-start):
        raise ValueError("block range")
    for i in range(0,len(data),12):
        owner,stack = int(data[i:i+2],16),int(data[i+2:i+4],16)
        if owner>=192 or 48 <= (owner&63) < 63 or stack>=48 and stack!=63:
            raise ValueError("block index")
    with db:
        for pos,n,old in db.execute("SELECT part,total,data FROM block_parts WHERE device=? AND boot=? AND us=?",key):
            if n!=total or pos==start and old!=data:
                raise ValueError("conflicting block packet")
        db.execute("INSERT OR IGNORE INTO block_parts VALUES(?,?,?,?,?,?)",(*key,start,total,data))


def block_rows(db,key):
    from collections import Counter
    pending = ""
    for us,total in db.execute("SELECT DISTINCT us,total FROM block_parts WHERE device=? AND boot=? ORDER BY us DESC LIMIT 3",key):
        args = (*key,us)
        data = "".join(x[0] for x in db.execute(
            "SELECT data FROM block_parts WHERE device=? AND boot=? AND us=? ORDER BY part",args))
        parts = [json.loads(x[0]) for x in db.execute(
            "SELECT payload FROM task_parts WHERE device=? AND boot=? AND us=? ORDER BY part",args)]
        rows = [r for p in parts for r in p["rows"]]
        if len(data)!=total*12 or not parts or len(rows)!=parts[0]["total"]:
            pending = "新快照等待分包或缺包  "
            continue
        def name(index):
            if index==63:
                return "未归属"
            r = rows[index]
            return (r[0] or "未知") + (f" #{r[1]}" if r[1] else "")
        counts = Counter()
        for i in range(0,len(data),12):
            owner,stack = int(data[i:i+2],16),int(data[i+2:i+4],16)
            if any(j!=63 and j>=len(rows) for j in (owner&63,stack)):
                return "块索引不匹配",[]
            region = ("RAM","其他","PSRAM")[owner>>6]
            usage = "任务栈 · "+name(stack) if stack!=63 else "普通堆 · 用途未知"
            counts[name(owner&63),region,usage,int(data[i+4:i+12],16)] += 1
        entries = [(*k,n,k[-1]*n) for k,n in counts.items()]
        status = " · 统计受限" if parts[0]["flags"]&14 else ""
        return pending+f"开机 {us/1e6:.1f} 秒 · {total} 块"+status, sorted(entries,key=lambda r:-r[-1])
    return pending or "无分块数据，等待新固件或下次采样",[]


def timing_rows(samples):
    for s in samples:
        if "timing" not in s:
            continue
        calls,handler,reads,touch,sends,serial = s["timing"]
        dt,frames,_,draw,flush = s["display"][:5]
        yield (round(s["uptime"]/1e6,2),round(dt/1000,2),calls,handler/1000,reads,
               touch/1000,frames,draw/1000,flush/1000,sends or None,serial/1000 if sends else None)


def batches(db, key):
    result, pending = [], ""
    for us, in db.execute("SELECT DISTINCT us FROM task_parts WHERE device=? AND boot=? ORDER BY us DESC LIMIT 4", key):
        parts = [json.loads(x[0]) for x in db.execute(
            "SELECT payload FROM task_parts WHERE device=? AND boot=? AND us=? ORDER BY part", (*key,us))]
        snap = parts[0]
        rows = [r for p in parts for r in p["rows"]]
        if len(rows) != snap["total"]:
            if not result and not pending:
                pending = f"最新分包未齐 {len(rows)}/{snap['total']}，等待或缺包"
            continue
        result.append(dict(snap, rows=rows))
        if len(result) == 2:
            break
    return result, pending


def baseline_tasks(db, record):
    """Last complete task snapshot inside this exact detailed-mode window."""
    if record is None or json.loads(record["profile"])[2]!=2:
        return None
    batches_by_time = {}
    for us,payload in db.execute("""SELECT us,payload FROM task_parts WHERE device=? AND boot=?
            AND us BETWEEN ? AND ? ORDER BY us DESC,part""",
            (record["device"],record["boot"],record["start_us"],record["end_us"])):
        batches_by_time.setdefault(us,[]).append(json.loads(payload))
    complete = []
    for parts in batches_by_time.values():
        head = parts[0]
        rows = [r for part in parts for r in part["rows"]]
        if not head["flags"] and rows and len(rows)==head["total"]:
            complete.append(dict(head,rows=rows))
            if len(complete)==2:
                break
    if not complete:
        return None
    tasks = {}
    for row in ranked(complete):
        if row[1] is None:
            continue
        # Task IDs change across boots. Never pair ambiguous same-name tasks.
        tasks[row[0]] = row if row[0] not in tasks else None
    return tasks or None


def ranked(snaps):
    new = snaps[0]
    prev = snaps[1] if len(snaps)>1 else None
    before = {(r[1],r[0]):r for r in prev["rows"] if r[1]} if prev else {}
    for r in sorted(new["rows"], key=lambda row: -row[8]):
        name, tid, core, state, runtime, stack, low, ext, used, peak, ram, dma, ps, blocks = r
        old = before.get((tid,name))
        cpu = change = None
        if old:
            dt = new["us"] - prev["us"]
            diff = (runtime-old[4]) % 2**32
            if 0 < dt < 2**32 and diff <= dt:
                cpu = round(diff*100/dt, 1)
            if min(used,old[8]) >= 0:
                change = used-old[8]
        yield (name or "未归属", tid or None, *[v if v >= 0 else None for v in
               (used,peak,ram,dma,ps,blocks)], change, stack or None, low if tid else None,
               ("外部" if ext else "内部") if tid else None, cpu,
               ("不限" if core < 0 else core) if tid else None,
               ("运行","就绪","阻塞","挂起","删除","未知")[state])


def growth(samples):
    if len(samples)<60 or samples[-1]["uptime"] < 30000000 or any(
            a["seq"] != b["seq"]+1 for a,b in zip(samples,samples[1:])):
        return "趋势待采集（启动 30 秒后连续 60 次）"
    warnings = []
    for key in ("ram","psram"):
        means = [sum(s[key][0] for s in samples[i:i+10])/10 for i in range(0,60,10)]
        if all(a>b for a,b in zip(means,means[1:])) and means[0]-means[-1]>=1024:
            warnings.append(f"{key.upper()} 持续增长 {means[0]-means[-1]:.0f} B，需复核")
    return "  ".join(warnings) or "近 60 次未见连续六组均值递增 ≥1 KiB"


def open_window(root, db, current, stages, startup, versions):
    import tkinter as tk
    from tkinter import ttk
    from static_memory import analyze

    win = tk.Toplevel(root)
    win.title("内存明细 · 字节 B")
    win.geometry("1190x640")
    bar = ttk.Frame(win)
    bar.pack(fill="x", padx=10, pady=8)
    select = ttk.Combobox(bar, state="readonly", width=54)
    select.pack(side="left")
    for text,fn in (("开机内存",startup),("版本对比",versions)):
        ttk.Button(bar,text=text,command=fn).pack(side="right",padx=4)
    summary = ttk.Label(win,justify="left",wraplength=1120)
    summary.pack(fill="x",padx=12,pady=5)
    book = ttk.Notebook(win)
    book.pack(fill="both",expand=True,padx=8,pady=6)

    def table(title, columns, hint, hierarchy=False):
        page = ttk.Frame(book)
        book.add(page,text=title)
        ttk.Label(page,text=hint,wraplength=1080).pack(anchor="w",padx=6,pady=6)
        columns = columns.split()
        tree = ttk.Treeview(page,columns=columns,show="tree headings" if hierarchy else "headings")
        if hierarchy:
            tree.heading("#0",text="库 / 目标文件")
            tree.column("#0",width=390)
        for i,k in enumerate(columns):
            tree.heading(k,text=k)
            tree.column(k,width=144 if not i else 73,anchor="center")
        for orient,side,fill in (("horizontal","bottom","x"),("vertical","right","y")):
            scroll = ttk.Scrollbar(page,orient=orient,command=tree.xview if fill=="x" else tree.yview)
            scroll.pack(side=side,fill=fill)
            tree.configure(**{fill+"scrollcommand":scroll.set})
        tree.pack(fill="both",expand=True)
        tree.tag_configure("warn",foreground="#b53a14")
        return tree

    tasks = table("任务排行","任务 ID 当前堆 峰值 RAM DMA PSRAM 块数 净变化 栈块 栈最低余 栈区 CPU% 绑核 状态",
                  "按分配任务统计，DMA 属于 RAM。栈块含分配对齐，可能记在创建者名下，不能重复相加。CPU 按单核计算。— 表示未采集。")
    blocks = table("内存分块","分配任务 区域 用途 单块字节 数量 合计字节",
                   "每分钟采集，按任务、区域、用途和大小合并。栈按地址匹配快照，普通堆无法从分配任务推断调用函数。")
    blocks.column("用途",width=240)
    block_note = ttk.Label(blocks.master)
    block_note.pack(before=blocks,side="top",anchor="w")
    timing = table("分段耗时","开机秒 周期ms LVGL次数 LVGL毫秒 触摸次数 触摸毫秒 帧数 绘制毫秒 刷屏毫秒 发送次数 串口毫秒",
                   "各周期累计墙钟时间，含等待。LVGL 包含触摸及绘制等，不可相加或直接当作 CPU 占用。串口列对应上一发送周期。")
    modules = table("模块与开机","初始化阶段 开机秒 RAM变化 DMA变化 PSRAM变化 RAM占用 DMA占用 PSRAM占用",
                    "相邻阶段的全局变化，含并发活动。缺失前一阶段时不推算。")
    apps = table("应用回收","应用 模块 操作 编号 上级 RAM变化 DMA变化 PSRAM变化 剩余资源 结果",
                 "最近 200 条关闭和全周期记录。正值为全局净增长，需结合剩余资源复核，不能单凭增长判定泄漏。")
    audit = table("WiFi 回收验收","退出ID 场景 内存 综合判定 三轮趋势 无线任务 登记剩余 稳定末值 基准均值 末值差 最大块差 系统常驻 临时占用 延迟释放 样本序号 增长依据",
                  "最近 12 轮，单位 B。连续 30 条取末值，差额对同镜像同启动同模式基准，最大块对基准下限。DMA 与 RAM 重叠。"
                  "常驻为预热减冷启动，临时为运行采样峰值减末值，延迟为同条件首值减末值。全局变化不能直接归因给应用。"
                  "每次完整启停计一轮，取各页最大登记剩余。连续三轮递增提示疑似泄漏，PSRAM 还须累计超过 512 B。疑似缓存需复核，向右查看增长依据。— 表示缺测。")
    for name,width in (("退出ID",165),("内存",78),("无线任务",215),("登记剩余",110),("增长依据",460)):
        audit.column(name,width=width)
    audit_note = ttk.Label(audit.master)
    audit_note.pack(before=audit,anchor="w")
    audit_results = queue.Queue()
    audit_busy = False
    audit_key = None

    def replay(path, identity):
        from pathlib import Path
        import sqlite3
        from contextlib import closing
        try:
            from recovery import report
            with closing(sqlite3.connect(Path(path).as_uri()+"?mode=ro",uri=True)) as reader:
                reader.row_factory = sqlite3.Row
                reader.execute("BEGIN")
                rows = report(reader, identity[:2], identity[2])
            audit_results.put((identity,rows,"" if rows else "数据不足，未找到 WiFi 退出事件"))
        except Exception as exc:
            audit_results.put((identity,[],f"回放失败，数据不足 · {exc}"))

    libs = table("静态模块","RAM PSRAM Flash 其他","展开查看目标文件。按运行地址归类，静态区与动态堆分开看，Flash 节合计不等于镜像大小。",True)
    symbols = table("静态对象","变量 节 大小","按 ELF 对象大小排序，别名可能重叠。")
    symbols.column("变量",width=600)
    notice = ttk.Label(win)
    notice.pack(anchor="w",padx=10,pady=6)
    results = queue.Queue()
    active = None
    generation = 0
    sessions = {}
    previous = None

    def worker(image, ticket):
        try:
            results.put((ticket,analyze(image)))
        except Exception as exc:
            results.put((ticket,(str(exc),{},[],{})))

    def show_static(data):
        msg,regions,objects,totals = data
        notice.config(text=msg)
        kinds = ("RAM","PSRAM","Flash","其他")
        for lib in sorted({k[0] for k in totals}):
            files = sorted({k[1] for k in totals if k[0]==lib})
            values = [sum(totals[lib,f,k] for f in files) for k in kinds]
            node = libs.insert("","end",text=lib,values=values)
            for f in files:
                if f:
                    libs.insert(node,"end",text=f,values=[totals[lib,f,k] for k in kinds])
        if not totals:
            for name,_,size,kind in regions.values():
                libs.insert("","end",text=name,values=[size if k==kind else 0 for k in kinds])
        for row in objects:
            symbols.insert("","end",values=row)

    def fill(tree,rows):
        tree.delete(*tree.get_children())
        for row in rows:
            tree.insert("","end",values=["—" if x is None else x for x in row],
                        tags=("warn",) if (tree is apps and (row[-1] or (row[-2] or 0)>0))
                        or (tree is audit and row[3]=="异常") else ())

    def refresh():
        nonlocal active,previous,generation,audit_busy,audit_key
        key = sessions.get(select.get()) or current()
        if key is None or not sessions:
            sessions.update({f"{d} / {b} / {v}":(d,b) for d,b,v in db.execute(
                "SELECT device,boot,firmware FROM samples GROUP BY device,boot ORDER BY max(received) DESC")})
        if key is None:
            key = next(iter(sessions.values()),None)
        if key and key not in sessions.values():
            sessions[" / ".join(key)] = key
        select["values"] = ["跟随当前设备",*sessions]
        if not select.get():
            select.current(0)
        if not key:
            summary.config(text="等待串口采样")
            return
        samples = [json.loads(x[0]) for x in db.execute(
            "SELECT payload FROM samples WHERE device=? AND boot=? ORDER BY seq DESC LIMIT 60",key)]
        if not samples:
            return
        s = samples[0]
        identity = (*key,s["image"])
        if audit_key != identity:
            audit_key = identity
            fill(audit,[])
            audit_note.config(text="等待读取退出记录")
        if not audit_results.empty():
            ticket,rows,message = audit_results.get()
            audit_busy = False
            if ticket == identity:
                fill(audit,([round(v,2) if isinstance(v,float) else v for v in row] for row in rows))
                audit_note.config(text=message)
        if book.select()==str(audit.master) and not audit_busy:
            path = db.execute("PRAGMA database_list").fetchone()[2]
            if path:
                audit_busy = True
                threading.Thread(target=replay,args=(path,identity),daemon=True).start()
            else:
                audit_note.config(text="数据不足，未连接本地历史库")
        if active != s["image"]:
            active = s["image"]
            for t in (libs,symbols):
                t.delete(*t.get_children())
            notice.config(text=f"正在核对 ELF · {active}")
            generation += 1
            threading.Thread(target=worker,args=(active,generation),daemon=True).start()
        while not results.empty():
            ticket,data = results.get()
            if ticket==generation:
                show_static(data)
        snaps,pending = batches(db,key)
        note,details = block_rows(db,key)
        if getattr(blocks,"stamp",None)!=(key,note):
            blocks.stamp = key,note
            block_note.config(text=note)
            fill(blocks,details)
        fill(timing,timing_rows(samples))
        lines = [f"{key[0]} / {key[1]} · {active} · 最后采样 {s['uptime']/1e6:.1f} 秒   "+
                 "   ".join(f"{k.upper()} {s[k][0]:,} / {s[k][1]:,}" for k in ("ram","dma","psram","flash"))]
        if snaps:
            snap = snaps[0]
            count,size,caps = snap["fail"]
            warnings = [label for i,label in enumerate(("失败计数不可用","任务列表受限","堆统计受限","块明细受限"))
                        if snap["flags"] & (1<<i)]
            lines.append(f"快照 {snap['us']/1e6:.1f} 秒 · {snap['total']} 项 · 耗时 {snap['cost']} μs · PSRAM 工作区 {snap['workspace']} B · "+
                         (f"分配失败 {count} 次" + (f" 最近 {size} B / 0x{caps:x}" if count else "")
                          if not snap["flags"]&1 else "")+"  "+" ".join(warnings))
            if s["uptime"]-snap["us"] > 25000000:
                lines.append("快照已落后超过 25 秒，请检查串口分包")
            if snap["rows"] and not snap["flags"]&14:
                closest = min(samples,key=lambda p:abs(p["uptime"]-snap["us"]))
                diff = [closest[k][0]-sum(max(0,r[i]) for r in snap["rows"]) for i,k in ((10,"ram"),(12,"psram"))]
                if abs(closest["uptime"]-snap["us"])<=1500000:
                    lines.append(f"未归属差额（含统计口径与采样时差） RAM {diff[0]:+} B   PSRAM {diff[1]:+} B")
        else:
            lines.append("无完整任务快照，等待新固件数据")
        lines.append(pending+"  "+growth(samples))
        summary.config(text="\n".join(lines))
        stamp = key,tuple(x["us"] for x in snaps)
        if stamp!=previous:
            fill(tasks,ranked(snaps) if snaps else [])
            previous = stamp
        data = {i:json.loads(p) for i,p in db.execute(
            "SELECT stage,payload FROM startup WHERE device=? AND boot=?",key)}
        rows = []
        for i,name in enumerate(stages):
            if i not in data:
                rows.append((name,"缺测"))
                continue
            used = data[i]["used"]
            delta = [a-b for a,b in zip(used,data[i-1]["used"])] if i-1 in data else [None]*3
            rows.append((name,round(data[i]["us"]/1e6,3),*delta,*used))
        fill(modules,rows)
        fill(apps,db.execute("""SELECT app,module,CASE action WHEN 'lifetime' THEN '页面全周期'
            WHEN 'close' THEN '关闭' ELSE '回收检查' END,id,parent,ram,dma,psram,nullif(remaining,-1),result
            FROM operations WHERE device=? AND boot=? AND action IN ('close','lifetime','close_audit')
            ORDER BY seq DESC LIMIT 200""",key))

    def tick():
        refresh()
        timer[0] = win.after(2000,tick)

    timer = [None]
    def cleanup(event):
        if event.widget is win and timer[0]:
            win.after_cancel(timer[0])
    win.bind("<Destroy>",cleanup)
    select.bind("<<ComboboxSelected>>",lambda _:refresh())
    tick()
    return win
