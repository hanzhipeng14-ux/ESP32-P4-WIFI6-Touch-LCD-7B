# P4 桌面模拟器

设置 → TF 卡管理 → WiFi 文件服务。模拟器仅监听 http://127.0.0.1:8080/tf，手动打开，免密码。普通运行使用 output/simulator/sim-tf，模拟容量与格式化不代表此目录真实变化。仅放测试文件。关闭服务后运行 `python -B tests/check_file_service.py` 可单独在 output/files-时间戳 目录验证，需已构建模拟器和 Edge。

项目根目录运行 `simulator\build.cmd`，增量构建后启动 1024×600 客户区。需要 Visual Studio C++ x64 工具、工程自带 CMake、Ninja 和当前工程的 LVGL 源码。不读写串口，不调用固件构建流程。

自动验证使用 `pwsh -NoProfile -File simulator/verify.ps1`。每轮保留独立目录 `output/sim-日期-时间-毫秒`，查看 progress.log、home.bmp、settings.bmp 和终态标记。先核对终态与日志，再判断是否需要上板。编译产物位于 output/simulator，复制运行时 EXE、faces.a4、settings.a4、gemini.bgr 应放在同一目录。

## 运行范围

- 使用 firmware 下的 LVGL、首页、诊断页、WiFi 页面、测试应用、任务管理器、应用生命周期与手势源文件。鼠标左键模拟单指，底部 36 px 起手，向上 60 px 后松开回桌面，停留 350 ms 打开管理器。
- 窗口使用 RGB888 像素缓冲。PC 时间来自本机，双核、内存、COM、WiFi 和刷新率由 devices.cpp 提供模拟值。测试网络仅在本地改变状态，不要输入真实凭据。跟踪信息只输出到控制台。
- 自动检查通过 LVGL 指针输入走实际控件和触摸处理。检查首页、设置、无线网络、监控、测试应用、挂起恢复、全部结束与返回桌面。不能据此判断板端总线、真实内存、刷新率、看门狗或触摸硬件。
- 扩展页面优先在共享组件实现。新增依赖或源文件时同步 simulator/CMakeLists.txt 和模拟设备接口，并在 main.cpp 的 verify 中加入对应流程。模拟器验证不能代替硬件验收。

设置默认进入 TF 管理，模拟挂载、刷新、卸载与服务开关。settings.bmp、tf-share.bmp、tf-off.bmp 分别为默认、模拟共享、卸载状态。不会开启网络监听或读写真实存储卡。

P2 模拟器复用存储请求和状态切换，以模拟设备代替 SDMMC 和 FAT VFS。增加 tf-missing.bmp、tf-error.bmp、tf-full.bmp，分别检查缺卡、读失败、满卡。实机目录分类和文件服务未接入。

P3 在内存中模拟清理、格式化和目录统计。长按红色确认按钮满 3 秒执行模拟格式化，移动到按钮外或提前松开会清零进度。测试包含 tf-clean-prompt、tf-clean、tf-format-prompt、tf-hold、tf-formatted 截图。不会执行电脑文件清理或访问存储卡。

## 资源

原始设计来自用户提供的 esp32_p4_rgb888.html。gemini.bgr 保留原 SVG 背景和卡片在 1024×600 下的静态渲染，动态读数和时钟由 LVGL 生成。共 1843200 字节，按 B、G、R 顺序存储。faces.a4 为首页数字、状态栏与设置文案的 4 位灰度字形，索引见 home_fonts.c。更改文案时检查字形覆盖和资源大小。TF 字库未接入。
