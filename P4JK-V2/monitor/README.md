# APP 操作监控

### 地图画布与分段绘制

北向地图打开或恢复时看 map_canvas，切换视野复用。预留失败时先显示瓦片，完整视野后 map_canvas_retry 再试。航向模式不申请。低内存、无法拼接、挂起或退出时看 map_canvas_free，结合 map_left 和稳定后的堆、最大连续块判断回收。

新版 PC 可读取旧记录。使用新固件前重启 PC 监控，旧解析器会拒绝带 map_draw 的样本。地图分段按采样周期累计微秒，数据库保存在 samples.payload，界面换算为毫秒。前六项为 LVGL 软件绘制的瓦片、画布、仅缩放、仅旋转、旋转且缩放、预览。预览优先分类，每次调用只计一项。新版第 11～16 项为填充、透明填充、文字、图层、其它图片和边框阴影，嵌套调用只计外层。其余绘制扣除前六项及这些扩展项。CPU1 的 map_prev_copy 生成预览可与 UI 并行，不能累加到绘制时间。第 7～10 项为准备阶段的拼图、预览生成、PPA 缩放，以及刷屏等待。等待已包含在刷屏总时间内。各项是经过时间，包含被抢占，不等于任务 CPU 时间。缺字段不推定为零。

验收时保持同图层、缩放等级和预热条件，分别测静置、平移、双指缩放、航向旋转、退出再打开，对齐任务明细和慢帧。确认旋转与缩放实际非零、画布无重复申请、退出后内存回收。

### 地图行车记录

- 地图打开时 road_alloc 申请 2 KiB PSRAM，按系统采样序号记录，road_save 由加载任务空闲时每满 8 条写一次，挂起、结束时尝试补写。TF 根目录 P4ROAD1.BIN 上限 512 KiB 加 4 字节游标。TF 被占用、未挂载或掉电可能缺记录，dropped 为本次缓冲满后丢弃数。不会记录经纬度、SSID 或密钥。
- 从 TF 文件服务下载后使用 python -B monitor/road_log.py P4ROAD1.BIN > road.csv。按 boot 和 ms 对照，内存为可用字节及最大连续块，DMA 与 RAM 重叠。CPU 千分比，hz10、kmh10 除 10，负数及卫星 255 为缺测。flags 低位依次为解码、旋转、写、读、跟随、预取，step 对应 map_cache.hpp 的 Step。underruns 是本次启动 DSI 供数不足累计次数，不能仅凭复位判定蓝屏。
- 软复位后若保留上次有效快照，COM 同步上报 road_reset、road_cpu、road_z、road_dsi，时间为补报时刻，复位原因属于本次启动。map_jump 记录暂缓采用的跳点，map_marker 每秒合并插值帧并单列状态变化。map_course_plan、map_prefetch、map_ahead_put、map_ahead_hit 对照前向预取。车载复现、TF 导出和退出回收待验。

系统校时使用 system/clock。以 gps_sync、ntp_sync 的成功结果确认实际写入系统时间。ntp_request 表示一次网络请求周期，GPS 优先完成时记为 ntp_superseded。clock_zone 表示时区设置失败。监控排序与超时继续使用单调开机时间。验收时对比校时前后日期、北京时间跨日、断网和退出传感器后的走时，分别记录软件复位与完全断电结果。

INA226 异常时，ina_status 下记录失败类型及释放后的 SDA/SCL 电平。ina_addr_nack、ina_reg_nack、ina_timeout、ina_id、ina_mode、ina_pins 分别对应地址、寄存器、超时、标识、模式及引脚故障。ina_both_low、ina_scl_low、ina_sda_low、ina_both_high 仅描述采样瞬间，不能单独认定接线原因。状态不变时不重复发送。

设置中心传感器检测使用 system/sensors。sensor_open 记录页面申请，sensor_session 跟踪临时采集任务至驱动清理，ina_status、gps_link 合并同状态采样，仅记录首次结果和通信状态变化。sensor_info 进出详情，sensor_tab 切换详情，sensor_close 表示界面退出。退出后另核对 sensor_session 的结果及稳定后资源差额。GPS 通信成功不代表已定位。操作记录不存经纬度或原始报文。

TF 文件服务由 files_toggle 触发 files_on / files_off。核对启动、停止及 list、exists、get、upload、replace、mkdir、rename、delete 的结果和资源差额。操作记录不含用户路径、文件内容和凭据。服务持卡时禁止卸载和格式化，关闭后检查资源回收。

P3 的 tf_format_prompt、tf_clean_prompt 记录用户确认或取消，确认后 tf_format、tf_clean 跟踪后台实际完成。子操作 tf_mkfs、tf_dirs、tf_purge、tf_capacity、tf_scan 分别记录格式化重挂、建目录、清理、容量和分类统计。确认取消或状态失效不会发起破坏性操作。分类按文件逻辑字节统计，文件系统及簇开销单独以底色保留。清理只处理 /sys/cache 直属、非隐藏、非系统、非只读的 .tmp 临时文件。

P2 系统存储操作使用 system/storage 下的 tf_mount、tf_refresh、tf_eject，tf_capacity 通过 parent 关联挂载或刷新。请求结束记录实际结果，忙时拒绝，误差包括其他并行活动。启动早于 PC 连接时可能缺少开机操作，连接后可手动卸载、挂载、刷新核实。文件服务开关仅模拟。

TF 界面 P1 沿用 home_settings、home_back、home_wifi、home_monitor 和 swipe_home。模拟器 system/settings 下的 tf_demo_refresh、tf_demo_mount、tf_demo_share 仅用于界面演示，不能作为存储操作成功记录。

操作时间线实时、历史与筛选列表按开机时间从新到旧，同一时刻按 seq 倒序。实时仅取最近 200 条，回放按原时间正序。

WiFi 的 auto_on 表示开机申请保持，是否联网成功看 connect。manual_on / manual_off 改变手动持有，save_power 记录工作任务写入 NVS 的最终结果，快速切换可合并为最后状态。仅浏览列表不持有长期连接，Connect / Retry 会申请保持。Drop 仅断开本次连接。若要采冷启动基准，先在诊断页点 WiFi OFF，确认 save_power 成功再重启。

## 01.39 全部结束与失败重试

- 右侧 End All 按实例编号从新到旧处理本次快照。Retry All 仅收集当前回收失败的实例。批量中禁止新建、切换、恢复、重复结束和返回。空列表隐藏批量按钮。成功清空后返回桌面，仍有实例时留在管理器。
- 测试 APP 右侧 Normal 按钮循环切换 Stop Fail、Release Fail、Partial Fail、Normal。分别在停止、释放页面前、页面已释放而缓冲尚未释放时仅失败一次。预期残留登记数依次为 2、2、1，均含 65536 B 缓冲。页面本身登记字节为零。失败卡片不能恢复，点 Retry 或上滑重试。
- 操作清单包括 fault_mode 及 fault_normal / fault_stop / fault_view / fault_buffer，end_all / retry_all 下的 end_instance 或 retry_cleanup → close → close_audit 和失败时的 cleanup_failed，最后 batch_complete。单卡从 card_end 进入同一流程。按 id、parent 关联，批次总耗时看父操作，remaining 看回收审计。系统拆页中断批次时父操作记录失败，系统清理禁用模拟。
- 实机待验。四实例混合模式应关闭正常项、保留三张失败卡。先单项重试，再创建普通实例，Retry All 后普通实例应保留。最后全部结束，检查各实例末次审计归零、操作序号连续、监控及共享网络仍可用。退出后在场景 1 稳定至少 30 秒，同设备同镜像同条件对照冷启动或预热基准，DMA 单列。缺样不判通过。

## 01.37 系统导航

底部 36 px 由系统独占。有效上滑松手记录 `swipe_home`，停留记录 `swipe_hold`，取消记录 `gesture_cancel`。不记录坐标、轨迹或键值。父操作覆盖按下到路由完成。管理器打开、关闭和右侧 Home 分别记录 `manager_open`、`manager_close`、`manager_home`。挂起记录 `app_suspend`，路由失败记录 `switch_failed`。设置页沿用 WiFi 的 close 和 close_audit。id、parent 仅表示操作关系。

场景 2 表示任务管理器，场景 3 表示有实例驻留（含挂起）。两者保留采样但不参与诊断页基准。当前底部上滑距离 60 px，停留 350 ms。实机需核对右侧操作、停留后松手不穿透、键盘防误触和 WiFi 共享持有。

## 01.38 卡片与临时测试 APP

从管理器右侧 New Test 启动。test1～test4 表示可复用的测试槽位，操作 id 与 parent 保留原义。每次启动申请 64 KiB PSRAM 和一个 LVGL 页面，Add 1 更新实例计数。上滑回桌面保留资源，停留查看卡片。点击或 Restore 恢复，左右滑动或 Prev、Next 切换，卡片内上滑 90 px 或 End 结束。卡片仅展示状态、计数和已登记字节，不保存截图。

| 操作 | 监控记录 |
|---|---|
| 启动、分配、失败回滚 | new_test、app_start、test_alloc、失败时 close_audit |
| 计数与挂起 | increment、app_suspend |
| 卡片切换、取消、恢复 | card_prev、card_next、card_cancel、card_restore、app_resume |
| 结束及回收 | card_end、close、close_audit，失败保留实例 |

验收时开两实例分别计数并交替恢复，再测满四槽、内存不足和逐个结束。核对每次 close_audit 的 remaining、结果、操作序号，以及最终回桌面同条件的堆和最大块。登记字节不含 LVGL 子控件内部开销。WiFi 专用验收规则不用于测试 APP。无新增后台任务或外设。

## 纯净系统基准与版本对比

先重新打开新版 PC 监控，再更新固件。旧 PC 会拒收新增 scene 的采样。新版 PC 仍能读取旧固件和已有历史，缺少场景时显示「条件未知」，不依据 RSSI 或当前空闲量反推正式基准。

1. 从开机前保持普通监控连接，停在诊断页，先不要开启 WiFi。开机满 30 秒后，稳定观察 5 条，再连续采集 30 条。约开机 65 秒后检查「版本对比」的归档提示。提前开 WiFi 会错过本次冷启动基准。
2. 需要联网基准时点 WiFi ON，获得 IP 后保持静置。关闭 WiFi 并等待清理完成后采集预热基准。需要任务对比时打开「内存明细」并保持打开约 35 秒以上。明细模式独立分组，关闭后回普通模式。
3. 每个设备、镜像、启动和条件组合只保留首个合格窗口。COM 约每秒一条，相邻开机时间差须在 0.8～1.5 秒内，序号连续，操作游标不变。断连、模式或条件变化、监控降级都会重新观察。静置条件不等于内存已全部归还，延迟释放仍需单独验证。
4. 归档与差异在 PC SQLite 的 baselines、baseline_changes 中保存。按固件自报的版本/Git 标识、镜像哈希前缀、启动编号、接收时间、序号和时间范围追溯。dirty 保留原样，不假定等同于干净提交。默认对比此前最近归档的同条件不同镜像，缺少对照时仅展示当前值。按 Ctrl 选两条可手动比较，归档时间晚的当作新值。百分比的差值按百分点，其余相对变化以旧值为分母，旧值为零显示横线。
5. 系统峰值、最低空闲和最大连续块下限均为采样窗口内观测值。DMA 与内部 RAM 重叠。CPU 缺测不补零，仍使用固件原有统计。明细任务按名称比对，使用窗口内最后一份完整无标志快照，任务 CPU 取最近两份；重名不配对，缺包不推断任务消失。堆统计按分配者归属，不能把任务栈再累加。

固件 scene 为 [场景编号, WiFi 状态]。编号 1 只适用于现有 1024×600 RGB888、180° 诊断页；绘制缓冲位置及大小另行分组。WiFi 0 为忙碌或配网页面，1 为本次启动未申请，2 为初始化并释放后，3 为手动持有且已获 IP。以后改变显示配置或引入桌面、业务应用、TF 和后台服务时需要扩展场景标识，不能直接沿用当前基准。

## 故障记录

更新带复位上报的固件前先重启新版 PC 监控。旧 PC 会拒收带 reset 字段的采样。新版 PC 兼容原有 921600 采样，缺少 reset 时不推断复位原因。打开「故障记录」，按设备、固件和镜像筛选，勾选「仅异常」可查看异常及未知原因。每页 100 条，点「刷新」返回最新一页。

- 启动行来自每秒采样中的 reset（ESP-IDF 6.0.3 的 esp_reset_reason 数值）。同一设备及启动编号仅保存一次，时间为 PC 首次收到该报告的本地时间。软件复位不说明具体意图，上电也不能证明此前断电原因。PC 离线时只可在重连后取得当前启动的报告。
- 崩溃行识别 Guru Meditation、带核心编号的 abort、断言、任务栈溢出、堆损坏，也接收缺少报错头的核心寄存器转储。监控帧中断后混入的故障标志仍尝试提取，损坏帧仍按无效记录处理。缺头时核心仅表示首份转储来源。串口报错头不含启动编号，故标记为「未知」。同一连接最近 3 秒内有采样且未观察到启动切换时显示「未知·有候选」。设备和版本筛选包含候选信息，采样秒和资源值只代表候选帧。无候选或版本未知时在筛选框选择「未知」或「全部」查看。只保存分类、断言源文件名和行号、白名单任务名、核心、可用地址、MCAUSE/MTVAL 和候选采样，不保存原始串口文本或完整栈。
- 除中断看门狗外，崩溃分类还识别任务看门狗、栈溢出（含栈保护）、非法指令、读/写访问异常、CPU 锁死（Double exception）、调试异常和缓存异常。
- 任务看门狗告警行（`Task watchdog got triggered`）会记为「看门狗告警」，并收集随后列出的任务名和 CPU 编号到详情，30 秒内的告警合并为一行。它属于非致命告警，不代表设备已重启。当前固件未开启任务看门狗触发重启，所以这类告警不会产生复位原因。
- 分配失败来自明细模式任务快照的 fail 计数。计数增长时在故障表记一行「分配失败 N 次」，同一设备同一启动只保留一行并更新为最新计数。普通模式不发送该字段，因此普通模式下不会新增此类记录。
- 异常复位启动（非上电、外部、软件、深睡、SDIO、USB、JTAG 等正常复位）到达时，会把最近 60 秒内最近一条尚未归属的崩溃或看门狗告警行关联到该启动编号，界面显示「随后异常复位启动」。这只是时间相近的后验关联，不是严格归属，也不代表一定是该次崩溃导致的复位。
- 新版 PC 首次启动自动为 faults 表增加 event_id、detail、link_boot 列和唯一索引，已有记录保留，旧崩溃的归属也按未确认展示。每次新崩溃分配独立编号。同一连接中，自首次收到报错起 3 秒内连续重复的同核同内容报错头合并，寄存器按事件编号和核心补录。重启提示、重连或恢复带启动身份的遥测后重新计数。缺少边界时无法完全区分短时间内两次相同崩溃，跨连接也不推测为同一事件。
- 崩溃与启动两行不能直接相加统计事故次数。未开启固件转储，未更改看门狗策略。

## 丢包与分段

- 丢包分三类，分别记入 losses 表（设备、启动、类别、时间、累计条数、说明），同一设备同一启动同一类别只保留一行并累计。无效记录指无法解析的串口行；溢出指待处理数据超过 2048 字节被清空且其中含 `@P4JK ` 采样；缺口指同一启动内 seq 不连续，按差值累计，并记录最近一次缺口的序号范围。跨启动、重启或重连后不归入上一启动。
- 状态栏分别显示无效记录条数、序号缺口个数和趋势分段次数。序号缺口同时会清空实时趋势，重连或采样中断（3 秒无数据）也会。趋势图上在序号不连续或 uptime 跳变超过 3 秒处画一条竖直虚线，表示该处是分段点而非连续数据。
- 丢包只说明数据不完整，不等于设备异常；缺口与溢出可能与串口掉线、刷写让出或采样暂停同时发生，需结合操作记录和复位原因一起看。
- 新版 PC 首次启动自动创建 losses 表，不影响已有 samples、faults、operations 等表和记录。

## CPU 与内存排查

重新打开 PC 监控，进入「内存明细」。任务排行对已知系统任务按句柄补名。内存分块按分配者汇总，栈另列实际使用任务，普通堆无法由此推断具体调用点。进入明细时及其后约每分钟发送一批，每秒最多 60 块，上限 2048 块。缺包时等下一批，核对快照开机秒和受限提示。分段耗时展示最近 60 次样本，LVGL 总耗时含触摸和绘制，串口统计上一发送周期的 printf 和 fflush，均含等待。对比 CPU 时应同时查看分块发送期间和其余时段。旧固件没有新增数据。

## COM 按需模式

PC 和固件需一起升级。应用启动时切换 UART0 至 921600，保留引导和刷写速率。旧版 115200 实时监控不兼容，原有 SQLite 历史记录保留。

- 默认关闭监控。仍保留启动节点、设备诊断页自身的内存刷新、失败计数回调、IDF 堆追踪元数据和串口指令检查。没有 PC 遥测输出，系统控制台日志独立。
- 打开 PC 监控即进入普通模式，记录在线期间的操作，显示 CPU、FPS、内存和串口耗时。打开任一内存明细窗口后申请任务快照，关闭最后一个窗口释放明细工作区。
- PC 每秒发送 32 字节 ASCII 帧，依次为 @M1、模式 0/1/2、16 位启动标识、8 位已记录事件序号、3 位缺失节点掩码和 LF。数字字段采用小写十六进制。首次启动标识全零，收到第一条采样后对齐启动会话。
- 正常退出或断开时发送关闭指令。P4 复用约一秒的主循环，连续 5 秒无心跳后在下一次检查关闭。关闭会释放两块 PSRAM 缓存。关闭期间的操作未采集，断线前未保存的尾部记录可能丢失，同一次开机重连时提示无法补发的数量。断电重启后无法恢复未传数据。

## COM 实时连接

1. 需要刷入支持 @P4JK 串口记录的固件。旧 WiFi 监控固件不能发送新版数据。PC 依赖 pyserial 3.5，缺少时用启动程序的 Python 执行 python -m pip install -r monitor/requirements.txt。
2. 双击 [操作监控.cmd](操作监控.cmd)。默认 COM6，921600 8N1。成功收到采样后记住端口，具有唯一 USB 序列号的转换器可跟随端口变化。只发送监控模式、心跳和接收进度，不要求 IP、配对或 WiFi。若连接错误，点断开，选择串口再连接。
3. 拔线或 8 秒无采样后释放端口，等待 5 秒再试。手动断开暂停自动连接。编译刷写脚本请求 COM6 后暂停读取，脚本退出后恢复。第三方串口工具不参与锁协调。
4. 点击开机内存，按时间查看本次及历史启动的 RAM、DMA、PSRAM 用量和相邻差额。PC 根据 SQLite 请求缺失节点，串口每秒最多补一个已记录阶段，稍等约 9 秒再刷新。PSRAM 在 app_main 前由 IDF 初始化。开机 30 秒仅为定时参考，离线无首次 IP，失败或未到达阶段不填零。并发分配会影响差额。
5. CPU0、CPU1、RAM、DMA、PSRAM 和 Flash 同图显示百分比，下面是同时间轴的 LVGL FPS 与驱动同步频率。DMA 与内部 RAM 重叠。Flash 按应用分区统计。「历史采样（含旧版）」保留开机 30～90 秒内最早 10 条记录的查询，缺测不补零。
6. 普通控制台日志不会入库。仅收带 @P4JK 前缀的结构化数据。串口明文，无远程控制。保留历史数据库，旧无线绑定数据不再读取。断开期间不能补回全部实时采样。

## 显示性能对比

只有带 display 字段的固件可以提供帧率。完成一轮 LVGL 渲染算一帧，静止不重绘时可以是零。驱动同步频率统计 DPI on_vsync，在不支持独立 VSYNC 中断的芯片上可能来自 DMA 帧结束。横轴为最近 90 秒，重启或断线重新分段。旧样本缺测显示横线。

绘制耗时从渲染总时长扣除刷屏调用和等待，刷屏时间不含未阻塞的异步传输。刷新面积按分块像素总数除以整屏像素，重复覆盖可超过 100%。慢帧为渲染用时超过两倍 LVGL 配置周期的帧，当前阈值 66 ms。绘制缓冲位置和容量读取 LVGL 活动缓冲，不含三块面板帧缓存。

先保留内部 RAM，后测 PSRAM。用同一设备和同一页面，保持 RGB888、180°、亮度、网络和操作节奏一致。不同绘制缓冲配置可在历史采样中查看，正式基准不混合比较。帧率按时间加权，耗时和面积按帧数加权。不同启动不拼接。静态页面只反映实际重绘需求，不能代替同负载滑动实测。

## 电脑端查看记录

双击 [操作监控.cmd](操作监控.cmd) 启动，需要带 Tk 和 SQLite 的 Python 3。使用“导入记录”选择 UTF-8 JSONL，每行一条事件。数据保存在项目 output/monitor/operations.sqlite3。没有导入文件或设备事件时，操作列表为空。不得把测试数据当作设备数据。

选择设备、固件版本和启动会话后，按 APP、模块、操作筛选，勾选“仅异常”查看失败或未归还的资源。回放按开机时间排序，长间隔压缩到两秒。编号用于关联同次启动内的上级调用。序号缺失按已收到的最大序号计算，不能判断最后一条记录之后是否丢失。重复导入去重，冲突或无效记录会回滚整批。

## 每个新 APP 的验收清单

1. 在 APP 目录列出全部业务动作、对应事件名、代码入口、正常与失败用例。逐项覆盖触摸和输入、页面切换、刷新、挂起恢复、关闭、内存与任务、文件、传感器、网络和外设输出。无此功能时写明不适用。排查卡顿时关联 CPU、帧率及系统异常时间线。
2. 组件依赖 v2_trace。任务上下文使用 v2::trace::Scope，进入时传入静态常量标签和父编号，退出前设置 result。跨任务使用 begin 和 finish，保存独立 Operation，异步请求必须有完成、失败、取消或超时记录。标签只用固定英文标识，不传递用户数据和动态字符串。中断只发通知，交给任务追踪。
3. 每个实例有独立的资源登记表。先停止生产者，等在途回调完成，再用 release_all 回收并生成 close_audit。核对内存、DMA、PSRAM、定时器、任务、句柄、缓存、网络连接。已登记项归零不能证明无漏登。对比同条件启动前后的基准，检查反复开关及异常退出。
4. 对照真实记录逐项验证。缺操作、无终态、遗漏资源、敏感数据外泄或测试区间丢记录时不通过。保存去敏后的证据，禁止将设备记录提交到 Git。

## 当前 WiFi 接入示例与边界

- 冷启动默认关闭。Networks 为临时使用，打开扫描，返回时释放。选择 Connect 或 Retry 会申请手动保持，返回后继续联网；Drop 只断开，Forget 删除保存的网络。右下角 WiFi ON/OFF 显示按下后的动作。取消手动保持时，其他 APP 仍可持有网络。
- radio 增加 manual_on、manual_off、power_down。手动请求成功仅表示已接收。等 init 和 connect 结果及 IP 确认联网。power_down 结束时管理任务尚在退出，下一次稳定采样再比较内存。首次创建的 TCP/IP、默认事件循环、NVS 系统资源可能保留。关闭失败会阻止再次启动。
- 新 APP 或 OTA 客户端各自持有一个 wifi::Demand，调用 wifi::acquire 后检查返回值并等待 wifi::view(0).ip。最后一次网络操作结束，先关连接再 wifi::release。初始化失败重试须重新申请。关闭过程中申请返回忙，等停稳再试。未使用 WiFi 的开机阶段没有网络节点，PC 仍可走 COM。

- page 记录 open、close 和 lifetime（从创建前到成功回收或创建失败），resources 记录 close_audit。登记页面树与刷新定时器。扫描结果另由 WiFi 服务按代次释放，需实机核查扫描中退出。后台联网服务不属于页面私有资源。
- ui 记录 prev、next、rescan、input、clear、delete、join、retry、drop、forget、back。十个数字共用 input，不记录按键编号、输入值、SSID 或触点位置。
- WiFi 启动排查按开机秒对照 radio 时间点（零耗时，不采堆差额）。sta_init / sta_ready 是初始化及启动接口返回，sta_start 是启动事件，sta_call / sta_return 为连接调用，sta_config 表示配置失败，sta_assoc 为关联，sta_ip 为 IPv4 事件。上级编号为事件到达时的初始化或最近连接，迟到事件不能仅凭上级判因。
- sta_leave 保留驱动原因码，结合 sta_local 本机断开请求判断先后。终止前依次区分 sta_no_ap、sta_other、sta_down、sta_ip_err、sta_no_ip，附当轮匹配的原因码。sta_watch / ip_watch 表示监听失败，phase_lost 表示 12 条缓冲溢出。看完整时间线，不能只看异常。
- radio 记录 init、scan、join、connect、link_lost、disconnect、reconnect、forget，storage 记录 save_profile。UI 请求成功与实际连接成功分开看。连接超时和取消保留错误码。
- P4 在线暂存最近 64 条完成事件，每次最多发送 8 条。PC 按设备和启动确认已落库进度，不跨越未解释的缺口，重试按序号去重。未接 TF 卡，当前重启会丢失缓冲，覆盖时返回 lost。接口缓冲不足返回错误，不输出半条记录。
- v=1，device、boot、firmware 标识来源，seq 按完成顺序递增，id 和 parent 关联操作。start、end 为开机微秒，result 为 ESP 错误码。ram、dma、psram 为这段时间系统已用字节差额，DMA 是内部 RAM 的子集。remaining 为已登记的剩余项数，非检查事件使用 -1。并发操作的差额有重叠，不能累加或直接判定泄漏。

### INA226 采样重试
按同一次检测会话统计。ina_first_fail 记录首次采样失败事件（耗时不含原采样），ina_retry1、ina_retry2 记录两次重试各自的耗时及结果。三者的非零结果合计为失败尝试数，重试成功次数为重试恢复数。ina_status 和原因、线电平为最终状态变化诊断，不重复计数。共享数据在整轮失败时失效，界面仅在首次连续通信故障且上次读数不足 3 秒时标注旧值。

### 地图首屏操作清单

按 APP map 查看。保留父子编号，异步子操作可能晚于入口结束。按模块和只异常筛选，部分父操作汇总子错误，不重复计算。密码及 Key 不记输入、内容、位置或请求 URL。

| 模块 | 操作 |
|---|---|
| desktop / lifecycle / manager | home_map、app_start、app_suspend、app_resume、end_instance、retry_cleanup、close |
| config | map_settings、map_cfg_read（内部栈异步读取，查看子操作 map_dir_read 和按需 map_key_read，不含密钥内容）、map_key_read、map_submit、map_key_save、map_discard、map_leave |
| gps / core | map_receiver、map_position、map_plan、map_gps_stop。GPS 任务最终退出另见 system / sensors 的 sensor_session |
| wifi / clock | map_acquire、map_online、map_time、map_release |
| cache | map_load、map_scratch、map_tile、map_pixels、map_tmp_free、map_cancel、map_free |
| download | vec_get 底图、cva_get 中文注记。HTTP 结果按 0x50000 加状态码保存 |
| decode / render | vec_png、cva_png、vec_bgr、cva_blend、map_open、map_show。显示耗时到 LVGL 提交，屏幕刷新单独测 |
| ui / gps / cache | map_pan、map_pinch 按次记录，map_browse 暂停跟随、map_follow 手动回位、map_auto_follow 移动自动回位、map_turn 航向旋转、map_course_plan 前方预取规划（执行见 map_prefetch）、map_direction / map_dir_read / map_course_up / map_north_up 方向设置与读写、map_dir_low 内存不足回退北向上，map_hit 表示本批复用瓦片。下载和取消看 map_load、map_cancel |
| system / gps | gps_restore、gps_save、gps_status。仅设备本地 NVS 保留上次位置，串口不传坐标。采集结束以 sensor_session 为准 |
| ui / resources | map_retry、map_alloc、close_audit、cleanup_failed。登记为会话持有，瓦片增量看 map_pixels，回收看 map_free |

实机需复核同一镜像首屏、缺 Key、无定位、断网、错误响应、取消和结束重试。核对 lost、峰值、退出稳定差额与最大连续块。记录完整前不验收。

地图 HTTPS 排查时选 map / https，查看 net_connect、net_retry1 和 net_retry2。新连接记录初始化至请求头发送的总耗时。复用失败看 net_reuse，下载总耗时按上级 vec_get 或 cva_get 查看。单次超时配置 10 秒，整轮可能更久。根据 SDK 返回内容记录 net_errno、net_transport、net_tls、net_cert，未提供的明细不推断。net_url、net_status、net_headers、net_read 依次表示切换地址、HTTP 状态、响应头、正文各阶段错误。无 URL 和密钥。
net_ram、net_dma 低于 64、48 KiB 或 net_ram_block、net_dma_block 低于 32 KiB 时上报，结果字段编码为负的（可用字节数加一），仅这四项如此解码。释放旧客户端后若仍不足，终止请求。RAM 与 DMA 重叠不可相加。

实时采样 gps 可选数组依次为状态、使用星数、可见星数、会话毫秒、首次有效定位毫秒。状态 0～7 依次为未启用、等待串口、搜星、已定位、2D、3D、定位丢失、串口异常。星数或首次定位未知填 -1。旧固件显示未采集。回放需核对启动、室内等待、室外定位、拖动后暂停跟随、恢复、失锁及挂起退出。

地图注记和定位标记（2026-12-29）

- cva_get、cva_png、cva_blend 分别记录下载、解码和合成。仅 cva_blend 的 remaining 表示此次改变 RGB 值的像素数，-1 未统计，0 无可见变化，正值不作资源残留。该值含瓦片屏幕外部分，不能证明文字在屏幕可见。cva_retry 表示一次注记重试，按瓦片父编号关联。
- map_marker 记录定位标记数据更新。拖动及缩放期间的位置重排并入 map_pan、map_pinch，不记录坐标和航向值。验收对照 GPS 实时状态及画面，核对失锁、重新定位和退出回收。

## 地图缓冲及前后对比

使用 python -X utf8 -B monitor/map_compare.py 810bca324a7b4895 新启动编号，分别汇总开机前 180 秒。旧镜像 85b7ae5ba6083bb9。尽量复现相同联网、预热、视野和手势，前 140 秒内结束地图再等待 30 秒。手势取与操作时间相交的整段采样窗，显示帧率含静止时间，数据可能有缺口，不等同输入延时。对照前检查设备、启动、采样模式、操作缺失和场景。最大连续块最低值是各次采样中最大可分配块的最小值，DMA 和内部 RAM 重叠。

map_canvas 申请画布，map_back / map_back_free 申请及释放备用画布，map_pack 分片拼接（CPU1 或低内存回退），map_sheet 完整底图启用，map_sheet_hit 复用。map_label_show 包含已发布画布的局部修补。map_merge 按每批首次合并记一次，非取消次数。拼图耗时可与 LVGL 并行。map_peak、map_left 的 remaining 单位为 B，分别为本轮受管 PSRAM 缓冲申请峰值与清理后余额，在 map_free 期间发布，仅含瓦片、画布、过渡图和下载解码工作区，不含 LVGL、TLS、任务栈、会话或堆管理开销。未收到不能推断为零。退出核对 close_audit 和系统堆，挂起释放不等于实例结束。

### 地图内部 RAM、PPA 和 CPU1

map_fast、map_fast_free 对应每批 96 KiB 内部 RAM 解压工作区，按申请时可用 RAM 和 DMA 设门槛，失败沿用 PSRAM。map_cpu1、map_cpu1_end 对应临时 CPU1 任务启动和停止交接。实际解码与合成看 vec_png、cva_png、vec_bgr、cva_blend。任务栈 8 KiB 不计入 PSRAM 缓冲峰值。任务停止交接后检查明细中 map_decode 是否退出。

map_ppa、map_ppa_free 是独立 SRM 客户端注册和注销。map_pack 记录每张拼接，map_ppa_fail 为拼接回退，map_scale 为硬件缩放尝试。无事件可能是画布未就绪、裁剪越界、未触发或记录缺失。回放仍用 map_compare.py，采样窗 CPU 峰值不能替代每任务占用。

### 地图多路下载和分层显示

- 同时最多三个 HTTPS 客户端。net_lane1、net_lane2、net_lane3 成功时 remaining 记录响应正文大小，PC 按整次请求耗时计算有效速率，包含连接和重试。net_keep 指复用 HTTP 客户端发送请求，不能单独证明服务器维持了原 TCP 连接。net_close 表示会话池主动清理。空闲约 30 秒收缩到最多一路，前台取消 120 秒主动关闭，网络变化、挂起和内存紧张可提前关闭。无线需求在连接清理后释放。连接池空闲期间协调任务保留 12 KiB 栈。
- map_first 从底图调度开始计到首张可用（含缓存），不含联网和校时。map_bases、map_labels 分别计两阶段，map_show、map_label_show 是 LVGL 提交。map_prefetch 在可视区完成后尝试最多两张相邻底图。map_load 含预取，和旧版总耗时口径有差别。首屏速度另核对进入地图到首次 map_show 的时间差。
- 实机测试冷启动、连续拖动、快速缩放、断网恢复、挂起和退出。检查线路数、连接重建、地图底图先出现、注记逐张补全、map_left 与 close_audit。留连续 120 秒无新批次后再拖动，检查复用或服务器断开后的重连。序号缺失时不作完整验收。

- map_prev_read、map_prev_save 对应 TF 卡 /sys/cache/mapprev.bin 的历史预览，map_prev_copy、map_prev_show、map_prev_hide 记录过渡图准备、显示提交、移除。仅 map_prev_show 成功能说明已提交过渡图。首次没有缓存、位置不重叠、倍率超范围或内存不足时看加载提示。map_load 含预览读写，分开对比首图和注记耗时。
- python -B monitor/map_compare.py --seconds 0 启动编号 可回放整次启动，默认前 180 秒。序号缺口按全系统已入库最大序号减行数，不含尚未传到的尾部。连接时操作缓冲优先 4096 条，内存紧张回退 224 条。每轮最多 32 条，前 8 条后按 80 ms 预算控制。断开监控释放缓冲。

### P11～P14 与地图右下角

- map_vec、map_img、map_ter 表示选择。map_load_vec、map_load_img、map_load_ter 是实际加载批次，map_load 保留总耗时。vec_get/cva_get 兼容旧统计，分别表示底图与中文注记，map_jpeg 为 P4 硬件 JPEG 解码。三个图源各有历史预览，不是离线瓦片。界面下载分子为正在执行请求的线路（含连接及读取），分母为本批可用线路数；写卡仅指预览。
- map_early_pan、map_early_zoom、map_settle 表示发起调度，不代表完成。对照 map_plan、map_first、map_show 与 map_labels。map_drain 为视野变化后完成的在途底图。map_ahead_put 与 map_ahead_hit 为预取入缓存与首次使用。实际命中率按完整启动统计，未消费也计入分母。
- net_pool 按状态变化记录 HTTPS 线路，remaining=状态序号×4+最近观测连接数（空闲、下载中、建立连接、离线、等待校时、等待重连、内存受限、已释放，从 0 开始）。net_prime / net_reprime 为首次主动预连接和后续重连，耗时包含 HEAD 响应，不计作瓦片。net_available 是观测到池非空至清空的整秒数，批次内断线重连可能未计入。net_idle_fin 为空闲流可读或异常，net_probe_error 为 TCP 保活设置失败。断网或服务端关闭后可能短时为零。退出核对已释放和 map_free。
- net_core0/1 只说明请求起始执行核。net_handshake 从新客户端调用 open 前到连接回调（含 DNS/TCP/TLS，失败时至返回），net_send 是随后发送阶段，net_warm_open 是已有客户端打开耗时，net_wait_headers 为等待响应头。不能用合计值推断 TLS 独占。net_peer_close 表示响应不支持保持，net_trim_idle/link/limit/exit 对应主动收缩原因，勿将其与子操作 net_close 耗时相加。
- 核对 64 px 以上持续拖动、反向、双指缩放未松手、快速多次切图、离线、错误码、卡缺失和挂起退出。检查选中按钮和图片是否对应、注记对齐、RGB888 红蓝顺序、操作序号与稳定 30 秒后的堆和最大连续块。曾有地图场景 panic，继续检查故障记录。

### P15 三级地图缓存

使用 python -B monitor/map_compare.py --seconds 0 启动编号 回放完整启动。数据来自真实读写路径，无后台测速文件。对比各次测试时记下图层、缩放、网络和预热条件。使用操作时间线按 map / storage 筛选。

- map_l1 与 map_needed 按可见底图张数统计，含预取。map_l2_hit 为待写原图命中，map_tf_read 以有效字节区分命中和未命中，含打开、索引、读取和 CRC。L2 分母为 L2 命中加进入卡查询次数，卡不可用跳过的查询不计。统计包括周边预取。map_local_tile、map_local_label 反映实际解码提交，map_local_full 表示本地凑齐整屏，须结合来源判读。map_prev_* 只是预览。
- map_tf_queue 为入队后字节占用，map_tf_count 为首张和每 32 张采样，map_tf_peak 是队列分段峰值。队列和索引不包含在 map_peak/map_left 内，不直接相加估算物理峰值。map_tf_skip、map_tf_drop 表示跳过及丢弃可再下载数据，单独显示告警。
- map_tf_small、map_tf_road、map_tf_idle 分别记录行车小批、行车大批、长停或无有效速度的调度触发。实际写入结果以 map_tf_batch 为准。
- map_tf_batch 记录提交的图片字节与整批耗时，包含同步开销，map_tf_sync 为子操作，不重复相加。map_tf_pause 表示暂停，零字节批次不计入写速率。map_tf_khz 是实际协商频率。统计平均、P95、最长、有效 KiB/s；对照显示慢帧和最大连续块，不把有效速度当总线带宽。操作缺号不验收。

## 轨迹服务

按 APP track 筛选。trk_start、trk_stop 是独立服务的启动和停服。trk_point 的 remaining 是队列深度，trk_gap 是缓冲满累计丢点数。trk_save、trk_crc 为分批写卡及损坏告警。trk_action、trk_options、trk_config 分别记录设置操作、持久化和配置读取。trk_post、trk_check、trk_repair、trk_conflict、trk_sync、trk_sync_fail 记录上报、核对、补传、冲突和对账结果。trk_post 和 trk_repair 的 remaining 是该批点数，trk_sync 是已核对点数。trk_layer、trk_read、trk_draw、trk_release 分别为显示快照、历史加载、每秒累计绘制提交微秒、历史缓存释放。禁止记录密钥和坐标。退出地图保留已开启的采集服务，进行同条件对比。

### WiFi 与轨迹联网验收
按同一设备和启动筛选。wifi_auto、wifi_saved、wifi_join、wifi_switch 为自动、使用已保存凭据、手动输入、切换请求，最终以 connect、sta_ip 和 save_profile 为准。wifi_off 取消手动持有，其他服务可继续用网。
trk_online 表示检测到 IP 并触发上报。trk_pending 仅统计内存未发点，trk_checked、trk_missing 为本轮 TF 已核对和已知未补点数。两类计数不可相加。trk_post 的 0 点为心跳或实时定位，trk_repair 为补传批次，耗时看操作列。上报成功不等于全量对账完成，完整对账以 trk_sync 为准。trk_alloc、trk_retry 分别记录缓冲申请失败及失败原因和退避秒数。
实机待验收已保存网络空密码重连、新网络失败后旧凭据保留、地图退出时当前请求结束后释放、手动关网、离线落卡再联网补传、服务器不可达及同条件内存回收。不得记录凭据和坐标。

### 地图离线选网与 WiFi 设置验收

核对 map_acquire、wifi_best、scan、connect 下的 wifi_candidate（信号排名）与 sta_ip。两处已保存热点下，确认同名同认证只尝试一次，强网失败切换次强，已联网不切换。无热点时检查离线显示和退避。核对 wifi_on、wifi_off 留页，Scan 可重开，Back 退出。测试旧配置、满 8 项提示、忘记离线项、拿到 IP 才保存、轨迹触发同步。退出检查 map_release 和最后持有者释放后的 power_down，同镜像同预热状态比较稳定内存与最大连续块。禁止记录凭据。
