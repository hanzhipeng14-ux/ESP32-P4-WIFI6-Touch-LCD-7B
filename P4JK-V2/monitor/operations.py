"""V2 operation history. Only accept the typed telemetry schema, never arbitrary payloads."""
import json
from pathlib import Path
import re
import sqlite3

FIELDS = "v device boot firmware seq lost id parent app module action start end result ram dma psram remaining".split()
TEXT = {"device", "boot", "firmware", "app", "module", "action"}
NAMES = dict(net_connect="地图建立连接", net_retry1="地图重新连接 1", net_retry2="地图重新连接 2",
             net_reuse="复用连接失败", net_url="切换瓦片地址失败", net_status="地图服务器响应",
             net_headers="读取响应头失败", net_read="读取瓦片失败", net_errno="Socket 错误",
             net_transport="网络连接诊断", net_tls="TLS 底层错误", net_cert="证书校验失败",
             net_ram="内部 RAM 不足", net_dma="DMA 不足", net_ram_block="内部 RAM 连续块不足",
             net_dma_block="DMA 连续块不足",
             home_map="桌面打开地图", map_settings="地图设置", map_submit="提交地图配置",
             map_key_save="保存地图密钥", map_key_read="读取地图密钥", map_leave="退出地图设置",
             map_discard="放弃未保存的输入", map_open="创建地图视图", map_alloc="登记地图资源",
             net_lane1="地图线路 1", net_lane2="地图线路 2", net_lane3="地图线路 3",
             map_prefetch="周边底图预载", map_single="单路降级", net_keep="复用地图连接", net_close="关闭地图连接", vec_retry="重试底图",
             map_load_vec="加载矢量图层", map_load_img="加载卫星图层", map_load_ter="加载地形图层",
             map_vec="切换矢量地图", map_img="切换卫星影像", map_ter="切换地形图", map_jpeg="硬件解码 JPEG",
             net_available="HTTPS 池持续可用", net_pool="HTTPS 连接池", net_prime="HTTPS 预连接", net_reprime="HTTPS 主动重连",
             net_idle_fin="空闲连接失效或有未读数据", net_probe_error="TCP 保活设置失败",
             net_trim_limit="资源紧张收缩连接", net_trim_link="网络变化关闭连接",
             net_trim_idle="空闲收缩连接", net_trim_exit="退出关闭连接", net_trim_empty="清空无效连接",
             net_core0="请求起始 CPU0", net_core1="请求起始 CPU1",
             net_handshake="DNS/TCP/TLS 合计", net_send="发送请求", net_wait_headers="等待响应头",
             net_warm_open="复用请求打开", net_peer_close="响应不支持保持连接",
             map_drain="保留在途底图", map_early_pan="拖动提前调度", map_early_zoom="缩放提前调度",
             map_settle="视野稳定调度", map_ahead_put="前缘预取入缓存", map_ahead_hit="前缘预取命中",
             map_prev_read="读取历史预览", map_prev_save="保存地图预览", map_prev_copy="准备过渡图",
             map_prev_show="显示过渡图", map_prev_hide="移除过渡图",
             map_first="首张底图就绪", map_bases="底图阶段", map_labels="注记阶段", map_label_tile="处理单张注记",
             map_label_show="提交中文注记", map_decode="地图解码任务", map_cpu1="启动 CPU1 解码", map_cpu1_end="停止 CPU1 解码",
             map_fast="申请解码内存", map_fast_free="归还解码内存", map_ppa="注册地图加速",
             map_scale="硬件缩放预览", map_ppa_fail="硬件拼接回退", map_ppa_free="释放地图加速",
             map_sheet_hit="复用拖动画布", map_canvas="申请地图画布", map_pack="拼接地图瓦片", map_sheet="启用拖动画布",
             map_l1="已解码命中", map_needed="可见底图需求", map_local_tile="本地底图解码",
             map_local_label="本地注记合成", map_local_full="本地整屏命中",
             map_local_bases="查询本地底图", map_local_labels="查询本地注记",
             map_tf_idle="空闲分档触发写卡", map_tf_small="行车小批写卡", map_tf_road="行车大批写卡",
             map_l2_hit="待写缓存命中", map_tf_read="读取瓦片包", map_tf_batch="批量回写",
             map_tf_sync="同步文件", map_tf_queue="待写占用", map_tf_count="队列数量采样",
             map_tf_peak="待写峰值", map_tf_khz="TF 协商频率", map_tf_pause="写卡让出",
             map_tf_drop="清退未写缓存", map_tf_skip="内存保护跳过",
             cruise_moves="北向巡航视口移动次数", cruise_base="底图画布覆盖率", cruise_hit="预绘合成层命中率",
             cruise_ready="预绘提交至可用累计", cruise_work="CPU1 预绘累计耗时", pan_ppa_fail="预绘硬件裁剪回退",
             map_peak="地图缓冲峰值", map_left="地图缓冲未归还",
             map_direction="设置地图方向", map_cfg_read="异步读取地图配置", map_dir_read="读取地图方向", map_course_up="保存航向向上",
             map_north_up="保存北向上", map_dir_low="内存不足回退北向上", map_turn="按航向旋转地图",
             map_night="设置昼夜模式", map_night_read="读取昼夜模式", map_night_auto="保存自动昼夜",
             map_night_day="保存白天模式", map_night_on="保存黑天模式",
             theme_read="读取主题设置", theme_mode_save="保存昼夜模式", theme_bright_save="保存屏幕亮度",
             theme_dim_save="保存夜间地图压暗", theme_open="打开主题设置", theme_close="关闭主题设置",
             map_browse="手势暂停跟随", map_auto_follow="移动自动回位", map_course_plan="航向预取规划",
             map_marker="更新定位标记", map_hit="复用地图瓦片", map_pan="拖动地图", map_pinch="双指缩放", map_follow="回到定位",
             gps_restore="恢复上次位置", gps_save="保存定位", gps_status="定位状态变化",
             map_receiver="启动地图定位", map_position="选取定位中心", map_plan="计算可见瓦片",
             map_online="等待地图联网", map_time="等待地图校时", map_acquire="申请地图网络",
             map_release="归还地图网络", map_scratch="申请解码工作区", map_load="加载地图视野",
             map_pixels="申请瓦片像素", map_tile="处理单张瓦片", vec_get="下载地图底图", cva_get="下载中文注记",
             vec_png="解码 PNG 底图", cva_png="解码中文注记", vec_bgr="转换底图颜色",
             cva_retry="重试中文注记", cva_blend="叠加中文注记", map_show="提交瓦片显示", map_cancel="地图加载已取消",
             map_retry="重新加载地图", map_free="释放地图缓存", map_tmp_free="释放解码工作区", map_gps_stop="停止地图定位",
             home_settings="桌面设置", home_monitor="打开系统监控", home_wifi="桌面无线网络",
             gps_sync="GPS 系统校时", ntp_request="网络授时请求", ntp_sync="网络系统校时", clock_zone="北京时间设置",
             ntp_superseded="GPS 已校时，结束网络请求",
             ina_both_low="释放后两线均低", ina_scl_low="释放后 SCL 低", ina_sda_low="释放后 SDA 低",
             ina_both_high="释放后两线均高", ina_id="INA226 标识不匹配", ina_mode="INA226 采集模式不符",
             ina_reg_nack="寄存器无应答", ina_addr_nack="地址无应答", ina_pins="引脚配置失败", ina_timeout="总线超时",
             sensor_open="打开传感器检测", sensor_session="传感器采集及回收", sensor_close="退出传感器检测",
             ina_first_fail="电池首次读取失败", ina_retry1="电池重试 1", ina_retry2="电池重试 2",
             ina_status="电池通信状态", gps_link="定位通信状态", sensor_tab="切换传感器", sensor_info="切换通信详情",
             home_test="桌面测试应用", home_back="返回桌面", files_toggle="文件服务开关", files_on="启动文件服务", files_off="关闭文件服务",
             file_request="文件请求", list="浏览目录", get="下载", exists="检查重名", upload="上传", replace="覆盖文件", mkdir="创建目录", rename="重命名",
             tf_clean_prompt="确认缓存清理", tf_format_prompt="确认格式化", tf_scan="目录统计",
             tf_clean="清理缓存", tf_purge="清理临时文件", tf_format="格式化 TF 卡", tf_mkfs="格式化及重挂", tf_dirs="建立基础目录",
             tf_mount="挂载 TF 卡", tf_eject="安全卸载", tf_refresh="刷新容量", tf_capacity="读取容量",
             auto_on="开机自动连接", save_power="保存无线开关", manual_on="手动开启", manual_off="取消手动保持", power_down="关闭无线服务",
             lifetime="页面全周期", open="打开", close="关闭", close_audit="回收检查", scan="扫描", rescan="重新扫描",
             input="数字输入", prev="上一网络", next="下一网络", delete="删除", clear="清空",
             join="加入", retry="重试", drop="断开", back="返回", connect="连接",
             reconnect="重新连接", disconnect="断开连接", link_lost="连接丢失",
             save_profile="保存配置", forget="忘记网络", init="初始化",
             swipe_home="上滑回桌面", swipe_hold="上滑停留", gesture_cancel="手势取消",
             manager_open="打开任务管理器", manager_close="关闭任务管理器",
             manager_home="管理器返回桌面", app_suspend="挂起应用", switch_failed="切换失败",
             new_test="新建测试应用", app_start="启动应用", test_alloc="申请测试资源",
             increment="测试计数加一", card_restore="选择恢复", app_resume="恢复应用",
             card_prev="上一张卡片", card_next="下一张卡片", card_end="结束卡片应用",
             card_cancel="取消卡片手势", end_all="全部结束", end_instance="结束实例",
             retry_cleanup="重试回收", retry_all="重试全部失败项", cleanup_failed="资源回收失败",
             batch_complete="批量处理完成", fault_mode="切换故障模拟", fault_normal="正常模式",
             fault_stop="模拟停止失败", fault_view="模拟页面释放失败", fault_buffer="模拟部分释放失败")


def validate(row):
    if type(row) is not dict or set(row) != set(FIELDS):
        raise ValueError("字段缺失或含额外数据")
    for field in FIELDS:
        value = row[field]
        if field in TEXT:
            if not isinstance(value, str) or not re.fullmatch(r"[A-Za-z0-9_.-]+", value):
                raise ValueError("标识格式错误")
        elif type(value) is not int or not -(2**31) <= value < 2**63:
            raise ValueError("数值格式错误")
    if (row["v"] != 1 or not re.fullmatch("[a-f0-9]{12}", row["device"])
            or not re.fullmatch("[a-f0-9]{16}", row["boot"])
            or not 0 <= row["start"] <= row["end"] or row["remaining"] < -1
            or not 0 <= row["lost"] < row["seq"] or row["id"] <= 0 or row["parent"] < 0):
        raise ValueError("版本、设备、序号或时间无效")
    if row["action"] == "close_audit" and row["remaining"] < 0:
        raise ValueError("回收检查缺少资源数")


NAMES.update(sta_init="WiFi 初始化返回", sta_ready="启动接口返回", sta_start="收到 STA 启动事件",
             sta_call="发起连接", sta_return="连接接口返回", sta_config="连接配置失败",
             sta_assoc="已关联热点", sta_ip="收到 IPv4 事件", sta_leave="收到断开事件",
             sta_local="本机请求断开", sta_no_ap="关联查询失败", sta_other="热点不匹配",
             sta_down="网络接口未就绪", sta_ip_err="读取地址失败", sta_no_ip="IPv4 仍为空",
             sta_watch="WiFi 事件监听异常", ip_watch="IP 事件监听异常", phase_lost="阶段记录丢失")
WIFI_REASONS = {1:"未指定", 2:"认证过期", 3:"离开认证", 4:"关联超时", 5:"接入设备过多",
                8:"离开关联", 9:"关联未认证", 15:"四次握手超时", 16:"组密钥更新超时",
                200:"信标超时", 201:"未找到热点", 202:"认证失败", 203:"关联失败",
                204:"握手超时", 205:"连接失败", 208:"关联等待过长", 210:"安全模式不兼容",
                211:"认证模式不达标", 212:"信号低于阈值"}
NAMES.update(trk_start="轨迹服务启动",trk_stop="轨迹服务停止",trk_point="轨迹采集",trk_options="保存轨迹选项",
             trk_action="轨迹设置操作",trk_config="读取上报配置",trk_post="轨迹上报",trk_repair="补传缺失点",
             trk_conflict="轨迹冲突",trk_check="核对轨迹编号",trk_crc="轨迹损坏",trk_save="批量保存轨迹",
             trk_layer="申请轨迹图层",trk_release="释放历史轨迹",trk_read="装入历史轨迹",
             trk_gap="轨迹缓冲已满",trk_draw="轨迹绘制",trk_sync="对账完成",trk_sync_fail="对账未完成")
NAMES.update(map_merge="合并相邻地图请求",map_back="申请地图后台画布",map_back_free="释放地图后台画布")
NAMES.update(map_canvas_free="释放地图画布",map_canvas_retry="重试申请地图画布")
NAMES.update(road_alloc="申请行车记录缓冲",road_reset="上次地图复位", road_cpu="复位前双核", road_z="复位前地图层级",
             road_dsi="复位前供数不足累计",road_save="写入行车诊断",map_jump="暂缓采用定位跳点")
NAMES.update(wifi_auto="自动连接已保存网络", wifi_saved="手动连接已保存网络", wifi_switch="切换网络",
             wifi_best="地图按信号选网", wifi_candidate="尝试已保存网络",
             wifi_join="手动输入连接", wifi_on="开启手动联网", wifi_off="关闭手动联网", trk_online="联网触发同步",
             trk_pending="内存待上传", trk_checked="本轮已核对", trk_missing="已知待补传",
             trk_retry="上传退避", trk_alloc="同步缓冲申请失败")
TRACK_COUNTS = ("trk_pending","trk_checked","trk_missing","trk_online","trk_post","trk_repair",
                "trk_point","trk_gap","trk_read","trk_sync","trk_sync_fail")
MEASURED = TRACK_COUNTS + ("cruise_moves","cruise_base","cruise_hit","cruise_ready","cruise_work","trk_draw","trk_retry","trk_alloc","road_reset","road_cpu","road_z","road_dsi","wifi_candidate","sta_leave","phase_lost","sta_no_ap","sta_other","sta_down","sta_ip_err","sta_no_ip","net_pool","net_available","cva_blend","map_peak","net_lane1","net_lane2","net_lane3",
            "map_l1","map_needed","map_l2_hit","map_tf_read","map_tf_batch","map_tf_khz",
            "map_tf_queue","map_tf_count","map_tf_peak")


class History:
    def __init__(self, path):
        self.db = sqlite3.connect(path)
        self.db.row_factory = sqlite3.Row
        self.db.execute("""CREATE TABLE IF NOT EXISTS operations(
            v INTEGER, device TEXT, boot TEXT, firmware TEXT, seq INTEGER, lost INTEGER,
            id INTEGER, parent INTEGER, app TEXT, module TEXT, action TEXT, start INTEGER,
            end INTEGER, result INTEGER, ram INTEGER, dma INTEGER, psram INTEGER, remaining INTEGER,
            PRIMARY KEY(device,boot,seq))""")

        self.db.execute("""CREATE INDEX IF NOT EXISTS track_recent ON operations(device,boot,action,seq)
                           WHERE app='track'""")

    def track_summary(self, session):
        def latest(action, success=False):
            extra = " AND result=0" if success else ""
            return self.db.execute("""SELECT remaining,end,result FROM operations
                WHERE device=? AND boot=? AND app='track' AND action=?""" + extra +
                " ORDER BY seq DESC LIMIT 1", (session["device"],session["boot"],action)).fetchone()
        def count(name):
            row=latest(name)
            return str(row["remaining"]) if row and row["remaining"]>=0 else "—"
        def when(name):
            row=latest(name,True)
            return f"开机 {row['end']/1e6:.1f}s" if row else "—"
        return (f"轨迹 · 内存待发 {count('trk_pending')} 点    已核对 {count('trk_checked')} 点"
                f"    已知待补 {count('trk_missing')} 点    最近上报成功 {when('trk_post')}"
                f"    最近完整对账 {when('trk_sync')}")

    def ingest(self, lines):
        count = 0
        seen = False
        with self.db:
            for number, line in enumerate(lines, 1):
                if not line.strip():
                    continue
                try:
                    row = json.loads(line)
                    validate(row)
                except (ValueError, RecursionError) as error:
                    raise ValueError(f"第 {number} 行格式不符，已取消整批导入") from error
                seen = True
                values = tuple(row[k] for k in FIELDS)
                cursor = self.db.execute("INSERT OR IGNORE INTO operations VALUES(" +
                                         ",".join("?" for _ in FIELDS) + ")", values)
                if not cursor.rowcount:
                    old = self.db.execute("SELECT * FROM operations WHERE device=? AND boot=? AND seq=?",
                                          (row["device"], row["boot"], row["seq"])).fetchone()
                    if any(old[k] != row[k] for k in FIELDS if k != "lost"):
                        raise ValueError(f"第 {number} 行序号冲突，已取消整批导入")
                count += cursor.rowcount
            if not seen:
                raise ValueError("没有事件记录")
        return count

    def sessions(self):
        return self.db.execute("""SELECT device,boot,firmware,count(*) AS total,max(seq)-count(*) AS missing
            FROM operations GROUP BY device,boot ORDER BY max(rowid) DESC""").fetchall()

    def events(self, session, app="", module="", action="", failed=False, recent=False, newest=False):
        sql = "SELECT * FROM operations WHERE device=? AND boot=?"
        params = [session["device"], session["boot"]]
        for key, value in (("app", app), ("module", module), ("action", action)):
            if value:
                sql += f" AND {key}=?"
                params.append(value)
        if failed:
            sql += " AND (result<>0 OR (remaining>0 AND action NOT IN ("+",".join("?" for _ in MEASURED)+")))"
            params.extend(MEASURED)
        if recent:
            sql = "SELECT * FROM (" + sql + " ORDER BY seq DESC LIMIT 200)"
        order = " ORDER BY start DESC,seq DESC" if newest else " ORDER BY start,seq"
        return self.db.execute(sql + order, params)


def result_label(row):
    action=row["action"]
    if action in ("cruise_base","cruise_hit"):
        return f"{row['remaining']/10:.1f}%"
    if action in ("cruise_ready","cruise_work"):
        return f"{row['remaining']/1000:.1f} ms"
    if action=="cruise_moves":
        return f"{row['remaining']} 次"
    if action=="wifi_candidate":
        return f"信号排名第 {row['remaining']} 个"
    if action=="trk_draw" and not row["result"]:
        return f"{row['remaining']} µs"
    if action in TRACK_COUNTS or action in ("trk_retry","trk_alloc"):
        n,code=row["remaining"],row["result"]
        reason={-1:"请求失败",257:"内存不足",259:"状态异常",260:"报文超长",
                263:"超时",264:"响应异常",265:"校验失败",409:"HTTP 409 冲突"}.get(code)
        if not reason:
            reason=f"HTTP {code}" if 400<=code<=599 else f"错误 {code}"
        if action=="trk_retry":
            return f"{reason} · {n}s 后重试"
        if code:
            return reason + (f" · {n} 点" if n>0 else "")
        if action=="trk_post" and n==0:
            return "心跳 / 实时定位"
        return f"{n} 点" if n>=0 else "成功"
    if action.startswith("road_"):
        n=row["remaining"]
        if action=="road_reset": return {4:"程序异常",5:"中断看门狗",6:"任务看门狗",7:"看门狗",9:"欠压"}.get(n,f"复位原因 {n}")
        if action=="road_cpu":
            return " / ".join(f"{(x-1)/10:.1f}%" if x else "缺测" for x in divmod(n,1002))
        if action=="road_z": return f"Z{n}"
        if action=="road_dsi": return f"{n} 次"
    if action=="phase_lost": return f"丢失 {row['remaining']} 条"
    if action in ("sta_leave","sta_no_ap","sta_other","sta_down","sta_ip_err","sta_no_ip"):
        n=row["remaining"]
        reason=f"{n} {WIFI_REASONS.get(n,'未知原因')}" if n else "无原因码"
        if action=="sta_leave": return reason
        err=row["result"]
        return (f"错误 {err} · " if err!=-1 else "") + reason
    if not row["result"]:
        n=row["remaining"]
        if action=="net_available": return f"{n} 秒"
        if action=="net_pool":
            states=("空闲","下载中","建立连接","离线","等待校时","等待重连","内存受限","已释放")
            return f"HTTPS {n%4}/3 {states[n//4]}" if 0<=n<len(states)*4 else "状态未知"
        if action=="map_tf_khz": return f"{n/1000:g} MHz"
        if action in ("map_l1","map_needed","map_tf_count"): return f"{n} 张"
        if action in ("map_l2_hit","map_tf_queue","map_tf_peak","map_tf_drop","map_tf_skip"): return f"{n:,} B"
        if action=="map_tf_read" and not n: return "未命中"
        if action=="map_tf_batch" and not n: return "已让出"
    if action in ("net_lane1","net_lane2","net_lane3","map_tf_read","map_tf_batch") and not row["result"]:
        size=row["remaining"]
        dt=row["end"]-row["start"]
        return f"{size:,} B · {size*1e6/1024/dt:.1f} KiB/s" if dt else f"{size:,} B"
    if row["action"] in ("map_peak","map_left"):
        return f"{row['remaining']:,} B"
    if row["action"]=="cva_blend" and not row["result"]:
        count=row["remaining"]
        return "旧版未统计" if count<0 else f"改变 {count:,} 像素" if count else "无可见变化"
    if row["remaining"] > 0:
        return f"残留 {row['remaining']} 项 / {row['result']}"
    if row["result"] and row["app"] == "map":
        code = row["result"]
        action = row["action"]
        if action in ("net_ram", "net_ram_block", "net_dma", "net_dma_block") and code < 0:
            return f"可用 {-1-code:,} B"
        if action == "net_errno":
            return f"errno {code}"
        if action == "net_tls":
            return f"TLS {code:#x}"
        if action == "net_transport":
            return {0x8001:"DNS 解析失败", 0x8002:"创建 Socket 失败",
                    0x8003:"地址族不支持", 0x8004:"TCP 连接失败",
                    0x8005:"Socket 配置失败", 0x8006:"连接超时",
                    0x8008:"对端关闭连接", 0x8009:"握手超时",
                    0x801A:"TLS 握手失败"}.get(code, f"传输错误 {code:#x}")
        if action == "net_cert":
            reasons = [text for flag,text in ((1,"已过期"),(4,"域名不匹配"),(8,"不受信任"),
                                               (0x200,"尚未生效")) if code & flag]
            return f"{code:#x} " + "、".join(reasons or ["校验失败"])
        if 0x50000 <= code < 0x50400:
            return f"HTTP {code - 0x50000}"
        if row["action"] == "map_position" and code == 261:
            return "无定位，使用示例中心"
        if row["action"] == "map_key_read" and code == 0x1102:
            return "尚未设置 Key"
        if code == 0x7002:
            return "连接失败，请检查网络与校时"
        if code == 264:
            return "响应或图片无效"
        if code == 260:
            return "图片超出容量"
    if row["result"] == 261 and row["action"] in ("ina_first_fail","ina_retry1","ina_retry2"):
        return "无应答"
    if row["result"]:
        return {257:"内存不足", 258:"参数无效", 259:"状态冲突", 261:"未找到",
                263:"超时"}.get(row["result"], f"失败 {row['result']}")
    return "登记项归零" if row["remaining"] == 0 else "成功"


def split_view(root, db):
    import tkinter as tk
    db.execute("CREATE TABLE IF NOT EXISTS monitor_settings(name TEXT PRIMARY KEY,value TEXT)")
    saved = db.execute("SELECT value FROM monitor_settings WHERE name='split_ratio'").fetchone()
    try:
        ratio = float(saved[0]) if saved else .65
        if not 0 < ratio < 1:
            ratio = .65
    except (ValueError,TypeError):
        ratio = .65
    split = tk.PanedWindow(root,orient="vertical",bg="#48738b",borderwidth=0,
                           sashwidth=9,sashrelief="flat",showhandle=True,
                           handlesize=7,handlepad=28,opaqueresize=True)
    split.pack(fill="both",expand=True)
    live = tk.Frame(split,bg="#101f30")
    log = tk.Frame(split,bg="#101f30")
    split.add(live,minsize=253,stretch="always")
    split.add(log,minsize=218,stretch="always")

    def resize():
        if not split.winfo_exists():
            return
        height = split.winfo_height() - 9
        if height >= 471:
            split.sash_place(0,0,max(253,min(height-218,round(height*ratio))))

    def remember(event):
        nonlocal ratio
        height = split.winfo_height()-9
        if height < 471:
            return
        ratio = split.sash_coord(0)[1]/height
        try:
            with db:
                db.execute("INSERT OR REPLACE INTO monitor_settings VALUES('split_ratio',?)",(str(ratio),))
        except sqlite3.Error as error:
            from tkinter import messagebox
            messagebox.showwarning("未保存布局",str(error),parent=root)

    split.bind("<Configure>",lambda _:split.after_idle(resize))
    split.bind("<ButtonRelease-1>",remember)
    return live,log


def launch():
    import tkinter as tk
    from tkinter import filedialog, messagebox, ttk
    root = tk.Tk()
    root.title("P4JK V2   ·   实时监控及操作记录")
    root.geometry("1280x860")
    root.minsize(880, 480)
    root.configure(bg="#101f30")
    style = ttk.Style()
    style.theme_use("clam")
    style.configure("Treeview", rowheight=30, font=("Microsoft YaHei UI", 10))
    style.configure("Treeview.Heading", background="#dce8f0", font=("Microsoft YaHei UI", 10, "bold"))
    folder = Path(__file__).resolve().parents[1] / "output" / "monitor"
    try:
        folder.mkdir(parents=True, exist_ok=True)
        history = History(folder / "operations.sqlite3")
    except (sqlite3.Error, OSError) as error:
        messagebox.showerror("历史数据库无法打开", str(error))
        root.destroy()
        return
    live_area, timeline = split_view(root,history.db)
    top = tk.Frame(timeline, bg="#101f30")
    top.pack(fill="x", padx=18, pady=2)
    tk.Label(top, text="操作时间线", font=("Microsoft YaHei UI", 17, "bold"),
             bg="#101f30", fg="white").pack(side="left")
    session_box = ttk.Combobox(top, width=28, state="readonly")
    session_box.pack(side="left", padx=8,fill="x",expand=True)
    bar = ttk.Frame(timeline, padding=4)
    bar.pack(fill="x", padx=18)
    filters = []
    for title in ("APP", "模块", "操作"):
        ttk.Label(bar, text=title).pack(side="left")
        box = ttk.Combobox(bar, width=11, state="readonly")
        box.pack(side="left", padx=(6,12))
        filters.append(box)
    failed = tk.BooleanVar()
    frame = ttk.Frame(timeline)
    frame.pack(fill="both", expand=True, padx=18, pady=4)
    headings = ["开机秒", "编号", "上级", "APP", "模块", "操作", "耗时 ms", "结果", "RAM Δ", "DMA Δ", "PSRAM Δ"]
    table = ttk.Treeview(frame, columns=headings, show="headings",height=1)
    for name, width in zip(headings, (100,60,60,95,90,132,95,140,90,90,100)):
        table.heading(name, text=name)
        table.column(name, width=width, minwidth=50, anchor="center")
    table.tag_configure("fail", foreground="#ad3030", background="#ffeded")
    table.tag_configure("audit", foreground="#086950", background="#e2f8ef")
    scroll = ttk.Scrollbar(frame, command=table.yview)
    slide = ttk.Scrollbar(frame, orient="horizontal", command=table.xview)
    table.configure(yscrollcommand=scroll.set, xscrollcommand=slide.set)
    frame.rowconfigure(0, weight=1)
    frame.columnconfigure(0, weight=1)
    table.grid(row=0,column=0,sticky="nsew")
    scroll.grid(row=0,column=1,sticky="ns")
    slide.grid(row=1,column=0,sticky="ew")
    track_status = tk.StringVar()
    tk.Label(timeline, textvariable=track_status, anchor="w", bg="#101f30", fg="#81e6c5").pack(fill="x", padx=18)
    status = tk.StringVar(value="离线历史  ·  导入操作 JSONL 文件开始查看")
    tk.Label(timeline, textvariable=status, anchor="w", bg="#101f30", fg="#81e6c5").pack(fill="x", padx=18, pady=(0,2))
    tk.Label(timeline, text="Δ 为操作期间系统已用字节变化，DMA 与内部 RAM 重叠。回收检查仅覆盖已登记资源。",
             anchor="w", bg="#101f30", fg="#c5d7e6").pack(fill="x", padx=18, pady=(0,1))
    sessions = []
    job = None

    def stop():
        nonlocal job
        if job is not None:
            root.after_cancel(job)
            job = None

    playing = False

    def show(play=False, live=False):
        nonlocal job, playing
        playing = play
        stop()
        if not sessions:
            return
        table.delete(*table.get_children())
        session = sessions[session_box.current()]
        track_status.set("轨迹 · 历史回放请看逐条操作" if play else history.track_summary(session))
        rows = history.events(session, *[b.get() if b.current()>0 else "" for b in filters], failed.get(),recent=live, newest=not play)
        table.yview_moveto(0)
        count = 0
        current = next(rows, None)
        def step():
            nonlocal count, job, current, playing
            job = None
            for _ in range(1 if play else 150):
                if current is None:
                    break
                r = current
                count += 1
                residual = -1 if r["action"] in MEASURED else r["remaining"]
                tag = "fail" if r["result"] or residual>0 else "audit" if residual==0 else ""
                last = table.insert("", "end", tags=(tag,), values=(
                    "%.3f"%(r["start"]/1e6), r["id"], r["parent"] or "—", r["app"], r["module"],
                    NAMES.get(r["action"],r["action"]), "%.3f"%((r["end"]-r["start"])/1000),
                    result_label(r), *[f"{r[k]:+d}" for k in ("ram","dma","psram")]))
                if play:
                    table.see(last)
                current = next(rows,None)
            if current is not None:
                delay = max(1, min(2000, (current["start"]-r["start"])//1000)) if play else 1
                job = root.after(delay, step)
            if not current:
                playing = False
            mode = "回放中（长间隔压缩至 2 秒）" if play and current else "实时操作（最近 200 条）" if live else "操作记录"
            status.set(f"{mode}    ·    已显示 {count} 条    ·    本次启动已收 {session['total']} 条    ·    序号缺失 {session['missing']} 条")
        step()

    def select(event=None):
        if not sessions:
            return
        session = sessions[session_box.current()]
        for box, key in zip(filters, ("app","module","action")):
            options = history.db.execute(f"SELECT DISTINCT {key} FROM operations WHERE device=? AND boot=? ORDER BY 1",
                                         (session["device"],session["boot"]))
            box["values"] = ["全部"]+[r[0] for r in options]
            box.current(0)
        show()

    def reload_sessions():
        sessions[:] = history.sessions()
        session_box["values"] = [f"{s['device']}   /   {s['firmware']}   /   {s['boot']}" for s in sessions]
        if sessions:
            session_box.current(0)
            select()

    def load():
        path = filedialog.askopenfilename(filetypes=[("操作事件","*.jsonl"),("全部文件","*.*")])
        if not path:
            return
        try:
            with open(path, encoding="utf-8-sig") as src:
                count = history.ingest(src)
            reload_sessions()
            messagebox.showinfo("导入完成", f"新增 {count} 条，重复记录已跳过")
        except (sqlite3.Error, ValueError, OSError) as error:
            messagebox.showerror("导入失败", str(error))

    for box in filters:
        box.bind("<<ComboboxSelected>>", lambda _: show())
    session_box.bind("<<ComboboxSelected>>", select)
    ttk.Checkbutton(bar, text="仅异常", variable=failed, command=show).pack(side="left")
    ttk.Button(bar, text="回放", command=lambda:show(True)).pack(side="right")
    ttk.Button(bar, text="显示全部匹配", command=show).pack(side="right",padx=8)
    ttk.Button(top, text="导入记录", command=load).pack(side="right")
    follow = tk.BooleanVar(value=True)
    ttk.Checkbutton(top,text="跟随实时操作",variable=follow).pack(side="right",padx=10)

    def live_events(device,boot):
        if playing or not follow.get():
            return
        saved = [b.get() for b in filters]
        sessions[:] = history.sessions()
        session_box["values"] = [f"{s['device']}   /   {s['firmware']}   /   {s['boot']}" for s in sessions]
        for i,s in enumerate(sessions):
            if (s["device"],s["boot"]) == (device,boot):
                session_box.current(i)
                for box,key,old in zip(filters,("app","module","action"),saved):
                    values = history.db.execute(f"SELECT DISTINCT {key} FROM operations WHERE device=? AND boot=? ORDER BY 1",
                                                (device,boot))
                    options = ["全部"]+[r[0] for r in values]
                    box["values"] = options
                    box.current(options.index(old) if old in options else 0)
                show(live=True)
                break

    reload_sessions()
    try:
        import dashboard
        dashboard.install(root,live_area,history,folder/"operations.sqlite3",live_events)
    except (ImportError,sqlite3.Error) as error:
        ttk.Label(live_area,text=f"实时监控未启动 {error}  请参阅 monitor/README.md").pack()
    root.mainloop()
    history.db.close()


if __name__ == "__main__":
    launch()
