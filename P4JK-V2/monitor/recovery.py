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
    # Parent and child complete in reverse order. A power-down during page
    # teardown is part of the same exit unless another session starts.
    ops = db.execute("""SELECT seq,id,parent,action,start,end,result,remaining FROM operations
        WHERE device=? AND boot=? AND app='wifi' AND action IN
        ('open','manual_on','init','close','close_audit','power_down')
        ORDER BY seq DESC LIMIT 200""", key).fetchall()
    groups = []
    starts = {}
    for op in sorted(ops, key=lambda x: (x["start"], x["seq"])):
        action = op["action"]
        if action in ("open", "manual_on", "init"):
            if groups:
                groups[-1].setdefault("until", op["start"])
            starts.setdefault("page" if action == "open" else "radio", op["start"])
            continue
        kind = "radio" if action == "power_down" else "page"
        if (not groups or "until" in groups[-1] or action in groups[-1]["events"]
                or op["start"]-groups[-1]["end"] >= WINDOW*1_000_000):
            if groups:
                groups[-1].setdefault("until", op["start"])
            groups.append(dict(events={}, end=0, start=None))
        group = groups[-1]
        group["events"][action] = op
        group["end"] = max(group["end"], op["end"])
        if kind in starts:
            start = starts.pop(kind)
            group["start"] = min(group["start"] or start, start)
    return groups[-12:]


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
        if (not profile or profile in seen or
                ("power_down" in group["events"] and profile[1] != 2)):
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
            if len(seen) == 2 and "power_down" in group["events"]:
                break


def report(db, key, image):
    bases = {tuple(json.loads(p)): json.loads(summary) for p, summary in db.execute(
        "SELECT profile,summary FROM baselines WHERE device=? AND boot=? AND image=?",
        (*key, image))}
    history = {}
    rows = []
    for index, group in enumerate(rounds(db, key)):
        events = group["events"]
        audit = events.get("close_audit")
        close = events.get("close")
        if close and audit and audit["parent"] != close["id"]:
            audit = None
        count = audit["remaining"] if audit and audit["remaining"] >= 0 else None
        failed = any(x["result"] for x in events.values()) or bool(count)
        ids = "+".join(str(x["id"]) for x in events.values())
        status = "异常" if failed else "通过" if count == 0 else MISSING
        found = False
        for profile, begin, last, first, peaks in windows(db, key, image, group):
            found = True
            layout, radio, mode, size, ext = profile
            label = ("", "冷启动", "预热", "联网")[radio] + ("明细" if mode == 2 else "普通")
            task = "数据不足（需切明细模式）"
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
                if total and not failed and ref is not None:
                    series.append((index, used))
                change = trend([v for _,v in series], k)
                delayed = first[k][0]-used if total and first[k][1] else None
                result = status
                if failed or task.startswith("异常") or change == "疑似泄漏":
                    result = "异常"
                elif change.startswith(MISSING) or not total or ref is None or block is None or task.startswith(MISSING):
                    result = MISSING
                rows.append((ids, label, k.upper(), result, change, task,
                             count if count is not None else "缺回收检查",
                             used if total else None, ref,
                             used-ref if total and ref is not None else None,
                             largest-block if total and block is not None else None,
                             warm-cold if None not in (warm,cold) else None,
                             peak-used if total and peak is not None else None,
                             f"延迟释放 {delayed}" if delayed and delayed > 0 else delayed, f"{begin['seq']}～{last['seq']}"))
        if not found:
            rows.append((ids, "未满连续30条", "—", "异常" if failed else MISSING,
                         MISSING, MISSING, count))
    return list(reversed(rows))
