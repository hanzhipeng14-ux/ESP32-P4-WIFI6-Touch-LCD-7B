"""只读比较指定两次地图启动，按相同操作分开统计。"""
import json
import sqlite3
import argparse
from pathlib import Path
from statistics import median


def summarize(db, boot, seconds=180):
    limit = seconds*1000000 if seconds else 2**63-1
    rows = db.execute("SELECT * FROM samples WHERE boot=? AND uptime<=? ORDER BY seq", (boot,limit))
    frames = [json.loads(r[-1]) for r in rows]
    ops = list(db.execute("SELECT action,start,end,result,remaining FROM operations "
                          "WHERE boot=? AND app='map' AND end<=? ORDER BY seq", (boot,limit)))
    if not frames or not ops:
        return ["无地图数据"]
    head = frames[0]
    out = [f"{head['firmware']} / {head['image']} / {boot}"]
    last, count = db.execute("SELECT max(seq),count(*) FROM operations WHERE boot=? AND end<=?",
                             (boot,limit)).fetchone()
    out.append(f"全系统已入库 {count} 条，至序号 {last} 缺 {last-count} 条" +
               ("，以下仅统计收到的记录" if last!=count else "，尾部待传未计"))
    def actions(name):
        return [(a,b,n) for k,a,b,e,n in ops if k==name and not e]
    for name in ("map_pan","map_pinch"):
        spans = actions(name)
        data = [r for r in frames if "display" in r and any(
            r["uptime"]-r["display"][0]<b and r["uptime"]>a for a,b,_ in spans)]
        count = sum(r["display"][1] for r in data)
        if not count:
            out.append(name+" 数据不足")
            continue
        us,_,_,draw,flush,_,slow,_,_ = map(sum,zip(*(r["display"] for r in data)))
        out.append(f"{name} {len(spans)}次 {len(data)}窗 {count}帧 {count*1e6/us:.1f} FPS "
                   f"绘制 {draw/count/1000:.1f} ms 刷屏 {flush/count/1000:.1f} ms 慢帧 {slow} "
                   f"CPU0峰值 {max(r['cpu'][0] for r in data)/10:.1f}% "
                   f"CPU1峰值 {max(r['cpu'][1] for r in data)/10:.1f}%")
    loads=actions("map_load")
    if loads:
        out.append(f"成功加载 {len(loads)}批 中位 {median(b-a for a,b,_ in loads)/1e6:.2f} s")
    for key in ("ram","dma","psram"):
        data=[r[key] for r in frames if r.get("scene",[0])[0]==3]
        if data:
            out.append(f"{key} 地图场景峰值 {max(v[0] for v in data)} B 最大连续块最低值 {min(v[2] for v in data)} B")
    opens=actions("map_open")
    shows=actions("map_show")
    if opens and shows:
        start=opens[0][0]
        first=min((b for a,b,_ in shows if a>=start),default=None)
        if first is not None:
            out.append(f"首次打开至首条底图提交记录 {(first-start)/1e6:.2f} s")
    visible=[]
    for a,b,_ in loads:
        ends=[e for t,e,_ in actions("map_labels") if a<=t<=e<=b]
        if ends:
            visible.append(max(ends)-a)
    if visible:
        out.append(f"加载开始至可视区注记完成 {len(visible)}批 中位 {median(visible)/1e6:.2f} s")
    for name in ("net_lane1","net_lane2","net_lane3"):
        downloads=actions(name)
        total=sum(n for _,_,n in downloads)
        elapsed=sum(b-a for a,b,_ in downloads)
        if elapsed:
            out.append(f"{name} {len(downloads)} 张 {total} B 有效速率 {total*1e6/1024/elapsed:.1f} KiB/s")
    need=sum(n for _,_,n in actions("map_needed"))
    if need:
        hits=sum(n for _,_,n in actions("map_l1"))
        out.append(f"L1 可见底图 {hits}/{need} ({hits/need:.1%})，含预取；整屏本地完成 {len(actions('map_local_full'))} 次")
    reads=[(a,b,n) for a,b,n in actions("map_tf_read") if n>0]
    attempts=sum(k=="map_tf_read" for k,*_ in ops)
    l2=len(actions("map_l2_hit"))
    if attempts or l2:
        out.append(f"L2 待写命中 {l2}/{l2+attempts}，TF 读命中 {len(reads)}/{attempts}" +
                   (f" ({len(reads)/attempts:.1%})" if attempts else "（无读卡请求）"))
    clocks=sorted({n/1000 for _,_,n in actions("map_tf_khz")})
    if clocks: out.append("TF 协商频率 "+" / ".join(f"{v:g} MHz" for v in clocks))
    for title,spans in [("TF 读取",reads),("TF 批写",[s for s in actions("map_tf_batch") if s[2]>0]),
                        ("TF 同步",actions("map_tf_sync"))]:
        if not spans: continue
        elapsed=sorted((b-a)/1000 for a,b,_ in spans)
        total=sum(elapsed)
        size=sum(n for _,_,n in spans if n>0)
        rate=f" 有效 {size*1000/1024/total:.1f} KiB/s" if size and total else ""
        out.append(f"{title} {len(spans)} 次 平均 {total/len(spans):.2f} ms "
                   f"P95 {elapsed[(95*len(spans)-1)//100]:.2f} ms 最长 {elapsed[-1]:.2f} ms{rate}")
    if need:
        high=max((n for name in ("map_tf_queue","map_tf_peak") for _,_,n in actions(name)),default=None)
        failures=sum(bool(e) for k,a,b,e,n in ops if k in ("map_tf_read","map_tf_batch"))
        out.append("队列峰值 "+(f"{high} B" if high is not None else "未记录")+
                   f" 读写失败 {failures} 次 让出 {len(actions('map_tf_pause'))} 次 "
                   f"跳过或清退 {sum(n for name in ('map_tf_drop','map_tf_skip') for _,_,n in actions(name))} B")
    ahead=len(actions("map_ahead_put"))
    used=len(actions("map_ahead_hit"))
    if ahead:
        out.append(f"前缘预取命中 {used}/{ahead} ({used/ahead:.1%})，未消费计入分母")
    for name in ("map_early_pan","map_early_zoom","map_settle","map_drain","map_cancel",
                 "net_core0","net_core1","net_handshake","net_warm_open","net_send","net_wait_headers",
                 "net_prime","net_reprime","net_idle_fin","net_probe_error",
                 "net_trim_exit","net_trim_idle","net_trim_limit","net_trim_link",
                 "net_peer_close","map_load_vec","map_load_img","map_load_ter","map_jpeg","map_first","map_bases","map_labels","map_prefetch","net_connect","net_keep",
                 "net_close","net_retry1","net_retry2","vec_retry","cva_retry","net_lane1","net_lane2",
                 "net_lane3","map_fast","map_fast_free","map_cpu1","map_cpu1_end","vec_png","cva_png",
                 "vec_bgr","cva_blend","map_ppa","map_ppa_fail","map_pack","map_scale","map_ppa_free",
                 "map_prev_read","map_prev_save","map_prev_copy","map_prev_show","map_prev_hide"):
        durations=[b-a for a,b,_ in actions(name)]
        failures=sum(1 for k,a,b,e,n in ops if k==name and e)
        if durations or failures:
            cost=f"{median(durations)/1000:.2f} ms" if durations else "无成功样本"
            out.append(f"{name} 成功 {len(durations)} 失败 {failures} 中位 {cost}")
    for name in ("map_peak","map_left"):
        values=[n for _,_,n in actions(name)]
        out.append(name+" "+(str(max(values))+" B" if values else "未记录"))
    ends=actions("map_free")
    if ends:
        end=ends[-1][1]
        opens=[a for a,b,_ in actions("map_open") if a<end]
        before=[r for r in frames if opens and r["uptime"]<opens[-1]]
        after=[r for r in frames if r["uptime"]>=end+30000000]
        if before and after and before[-1].get("scene")==after[0].get("scene") and before[-1].get("scene"):
            for k in ("ram","dma","psram"):
                old,new=before[-1][k],after[0][k]
                out.append(f"{k} 释放30秒后占用差 {new[0]-old[0]:+} B 最大连续块差 {new[2]-old[2]:+} B")
        else:
            out.append("释放对照数据不足或场景不同")
    else:
        out.append("无释放事件")
    return out


if __name__=="__main__":
    path=Path(__file__).resolve().parents[1]/"output/monitor/operations.sqlite3"
    with sqlite3.connect(path.as_uri()+"?mode=ro",uri=True) as db:
        parser=argparse.ArgumentParser()
        parser.add_argument("boot",nargs="+")
        parser.add_argument("--seconds",type=int,default=180,help="开机后统计秒数，0 为全部")
        args=parser.parse_args()
        if args.seconds<0: parser.error("秒数不能为负")
        for boot in args.boot:
            print(*summarize(db,boot,args.seconds),sep=chr(10))
