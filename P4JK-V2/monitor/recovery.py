"""Read-only WiFi recovery replay. One observation per exit and monitor profile."""
import json
from collections import deque

from live import condition, WINDOW
from memory_details import baseline_tasks

POOLS = ("ram", "dma", "psram")
MISSING = "数据不足"


def trend(values, pool):
    if len(values) < 3:
        return "数据不足（需3轮）"
    a, b, c = values[-3:]
    if a == b == c:
        return "稳定"
    if a < b < c and (pool != "psram" or c-a > 512):
        return "疑似泄漏"
    return "波动"


def rounds(db, key):
    ops = db.execute("""SELECT seq,id,parent,action,start,end,result,remaining FROM operations
        WHERE device=? AND boot=? AND app='wifi' AND action IN
        ('open','manual_on','init','close','close_audit','power_down')
        ORDER BY seq DESC LIMIT 200""", key).fetchall()
    groups = []
    current = None
    for op in sorted(ops, key=lambda x: (x["start"], x["seq"])):
        action = op["action"]
        if action in ("manual_on", "init", "open"):
            if groups:
                groups[-1].setdefault("until", op["start"])
            if current and not current["radio"] and action == "manual_on" and current["events"]:
                current["until"] = op["start"]
                groups.append(current)
                current = None
        if current is None:
            current = dict(events=[], radio=False, end=0, start=None, opens=0)
        if action in ("manual_on", "init", "open"):
            current["start"] = current["start"] or op["start"]
            current["radio"] |= action != "open"
            current["opens"] += action == "open"
            continue
        current["events"].append(op)
        current["end"] = max(current["end"], op["end"])
        if action == "power_down":
            groups.append(current)
            current = None
    if current and current["events"]:
        groups.append(current)
    return groups[-12:]


def sdio_blocks(db, key, group, begin, last, tasks):
    """Only use complete, matched task and allocation snapshots for this exit."""
    task = (tasks or {}).get("sdio_read")
    if not task or task[6] is None:
        return None
    # Block snapshots are less frequent than tasks. Allow a late snapshot
    # only while the same uninterrupted, idle observation continues.
    limit = last["uptime"]
    previous = last
    for payload, in db.execute("""SELECT payload FROM samples WHERE device=? AND boot=?
            AND seq>? ORDER BY seq LIMIT 16""", (*key,last["seq"])):
        s = json.loads(payload)
        if (s["uptime"] >= group.get("until", 2**63-1) or
                s["uptime"] > last["uptime"]+15000000 or
                s["seq"] != previous["seq"]+1 or
                not 800000 <= s["uptime"]-previous["uptime"] <= 1500000 or
                any(s[k] != last[k] for k in ("cursor","image","firmware","psram")) or
                condition(s)[0] != condition(last)[0]):
            break
        limit = s["uptime"]
        previous = s
    for us, total in db.execute("""SELECT DISTINCT us,total FROM block_parts
            WHERE device=? AND boot=? AND us BETWEEN ? AND ? ORDER BY us DESC""",
            (*key,begin["uptime"],limit)):
        args = (*key,us)
        parts = [json.loads(p) for p, in db.execute("""SELECT payload FROM task_parts
            WHERE device=? AND boot=? AND us=? ORDER BY part""",args)]
        rows = [r for part in parts for r in part["rows"]]
        if not rows or any(p["flags"] or p["total"] != len(rows) for p in parts):
            continue
        data = "".join(d for d, in db.execute("""SELECT data FROM block_parts
            WHERE device=? AND boot=? AND us=? ORDER BY part""",args))
        if len(data) != total*12:
            continue
        for i,r in enumerate(rows):
            if r[0] != "sdio_read" or r[1] != task[1] or r[12] != task[6]:
                continue
            sizes = sorted(int(data[j+4:j+12],16) for j in range(0,len(data),12)
                           if int(data[j:j+2],16) == 128+i and data[j+2:j+4] == "3f")
            if len(sizes) == r[13] == 3 and sum(sizes) == r[12]:
                return sizes
    return None


def classify(series, pool):
    values = [value for _,value,_ in series[-3:]]
    change = trend(values,pool)
    if pool != "psram" or change != "疑似泄漏":
        return change, ""
    blocks = [sizes for _,_,sizes in series[-3:]]
    if any(not sizes or len(sizes) != 3 for sizes in blocks):
        return change, "缺完整 SDIO 分块证据"
    # Fixed register block and two non-shrinking, 512-byte-aligned RX buffers.
    for fixed,left,right in blocks:
        if fixed != 68 or left < 516 or left % 512 != 4 or right % 512 != 4:
            return change, "分块不符合双缓冲特征"
    if any(list(col) != sorted(col) for col in zip(*blocks)):
        return change, "分块容量回落"
    growth = sum(blocks[-1])-sum(blocks[0])
    delta = values[-1]-values[0]
    if growth <= 0:
        return change, "SDIO 未扩容"
    note = f"三轮净增 {delta} B，sdio_read +{growth} B，余差 {delta-growth:+d} B"
    if abs(delta-growth) <= 512:
        return "疑似驱动缓存增长", note
    return change, note


def windows(db, key, image, group):
    # Stream the selected interval. Never bridge gaps, operations or mode changes.
    end = group["end"]
    window = deque(maxlen=WINDOW)
    seen, peaks, first = set(), {}, {}
    previous = None
    for payload, in db.execute("""SELECT payload FROM samples WHERE device=? AND boot=?
            AND image=? AND uptime BETWEEN ? AND ? ORDER BY seq""",
            (*key, image, group["start"] or end, group.get("until", 2**63-1)-1)):
        s = json.loads(payload)
        mode = s.get("monitor", [0])[0]
        if s["uptime"] < end:
            for k in POOLS:
                if s[k][1]:
                    peaks[mode,k] = max(peaks.get((mode,k), 0), s[k][0])
            continue
        profile = condition(s)[0]
        if not profile or profile in seen or profile[1] != 2:
            window.clear()
            previous = None
            continue
        if previous and (profile != condition(previous)[0] or previous["cursor"] != s["cursor"]
                         or previous["firmware"] != s["firmware"]
                         or s["seq"] != previous["seq"]+1
                         or not 800000 <= s["uptime"]-previous["uptime"] <= 1500000):
            window.clear()
        previous = s
        first.setdefault(profile, s)
        window.append(s)
        if len(window) == WINDOW:
            seen.add(profile)
            yield profile, window[0], s, first[profile], peaks
            window.clear()
            if len(seen) == 2:
                break


def report(db, key, image):
    bases = {tuple(json.loads(p)): json.loads(summary) for p, summary in db.execute(
        "SELECT profile,summary FROM baselines WHERE device=? AND boot=? AND image=?",
        (*key, image))}
    history = {}
    rows = []
    for index, group in enumerate(rounds(db, key)):
        events = group["events"]
        audits = [x for x in events if x["action"] == "close_audit"]
        closes = [x["id"] for x in events if x["action"] == "close"]
        complete = (closes and len(closes) == group["opens"] and
                    sorted(closes) == sorted(a["parent"] for a in audits) and
                    all(a["remaining"] >= 0 for a in audits))
        count = max((a["remaining"] for a in audits),default=-1)
        if not complete and count <= 0:
            count = None
        failed = any(x["result"] for x in events) or bool(count)
        ids = "+".join(str(x["id"]) for x in events)
        if not group["radio"] or events[-1]["action"] != "power_down":
            rows.append((ids,"非完整启停","—","异常" if failed else MISSING,
                         "不计轮",MISSING,count))
            continue
        status = "异常" if failed else "通过" if count == 0 else MISSING
        found = False
        for profile, begin, last, first, peaks in windows(db, key, image, group):
            found = True
            layout, radio, mode, size, ext = profile
            label = ("", "冷启动", "预热", "联网")[radio] + ("明细" if mode == 2 else "普通")
            task = "数据不足（需切明细模式）"
            sizes = None
            if mode == 2:
                tasks = baseline_tasks(db, dict(device=key[0], boot=key[1], profile=json.dumps(profile),
                                      start_us=begin["uptime"], end_us=last["uptime"]))
                task = "数据不足（缺完整快照）"
                if tasks:
                    if radio == 3:
                        task = "联网中，允许常驻"
                    elif "v2_wifi" in tasks:
                        task = "异常：v2_wifi 仍在"
                    else:
                        task = "未见 v2_wifi"
                        sizes = sdio_blocks(db,key,group,begin,last,tasks)
            for k in POOLS:
                def base(r, metric):
                    data = bases.get((layout, r, mode, size, ext), {})
                    return data.get(k.upper()+metric, [None])[0]

                cold, warm = base(1, " 平均"), base(2, " 平均")
                ref, block = base(radio, " 平均"), base(radio, " 最大连续块下限")
                used, total, largest = last[k]
                peak = peaks.get((mode,k))
                series = history.setdefault((profile, k), [])
                if not series or series[-1][0] != index-1 or failed:
                    series.clear()
                if total and status == "通过" and ref is not None and block is not None:
                    series.append((index, used, sizes))
                else:
                    series.clear()
                change,note = classify(series,k)
                delayed = first[k][0]-used if total and first[k][1] else None
                result = status
                if failed or task.startswith("异常") or change == "疑似泄漏":
                    result = "异常"
                elif change == "疑似驱动缓存增长":
                    result = "待复核"
                elif change.startswith(MISSING) or not total or ref is None or block is None or task.startswith(MISSING):
                    result = MISSING
                rows.append((ids, label, k.upper(), result, change, task,
                             count if count is not None else "缺回收检查",
                             used if total else None, ref,
                             used-ref if total and ref is not None else None,
                             largest-block if total and block is not None else None,
                             warm-cold if None not in (warm,cold) else None,
                             peak-used if total and peak is not None else None,
                             f"延迟释放 {delayed}" if delayed and delayed > 0 else delayed, f"{begin['seq']}～{last['seq']}",note))
        if not found:
            rows.append((ids, "未满连续30条", "—", "异常" if failed else MISSING,
                         MISSING, MISSING, count))
    return list(reversed(rows))
