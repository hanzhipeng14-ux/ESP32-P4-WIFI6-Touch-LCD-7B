# 手机GPS：安卓与iOS前台原型

P4 GPS诊断页新增“手机GPS：开/关”，默认关闭；手机扫描指定服务并手动选择设备。BLE默认MTU20字节可用。P4接收到有效包后优先手机，3秒超时退回独立保留的UART导航状态。手机位置最大年龄2秒、水平精度<=50m。不会虚构卫星数/HDOP或用于气压高度校准；现有依赖卫星质量的驾驶统计保持不满足状态，尚未适配手机精度。

## 手机应用构建（未构建，未签名）
安装Flutter后在本目录外执行 `flutter create --platforms=android,ios p4_phone_gps`，将main.dart复制到生成工程的lib/main.dart。执行 `flutter pub add flutter_blue_plus:1.35.5 geolocator:13.0.2 permission_handler:11.3.1`。此原型固定旧版API，若升级插件需重新核对API与许可。

Android app/src/main/AndroidManifest.xml的manifest下加入BLUETOOTH、BLUETOOTH_ADMIN(maxSdkVersion=30)、BLUETOOTH_SCAN、BLUETOOTH_CONNECT、ACCESS_FINE_LOCATION、ACCESS_COARSE_LOCATION权限。BLUETOOTH_SCAN可设usesPermissionFlags=neverForLocation。android compileSdk至少35，minSdk至少23。启动后授予附近设备与精确定位权限。

iOS Runner/Info.plist加入NSBluetoothAlwaysUsageDescription、NSBluetoothPeripheralUsageDescription、NSLocationWhenInUseUsageDescription，说明“通过蓝牙将本机位置发送给所选P4”。Podfile目标iOS13以上。用Mac/Xcode真机签名安装。未启用后台定位或蓝牙后台模式，离开应用停止发送。

BLE服务c35a1000-54d1-4895-9b26-6788e6a42110，写特征c35a1001-54d1-4895-9b26-6788e6a42110。20字节小端：0 magic50，1版本1，2纬度int32×1e7，6经度int32×1e7，10速度uint16厘米/秒，12航向uint16×100（65535未知），14精度uint16厘米，16定位年龄uint16毫秒，18序号uint16。约1Hz，写入带响应。GPS坐标保持WGS84，不在手机端转地图坐标。

## 验证与限制
未编译/上传P4，未构建APK/IPA，未双手机或电池并发实测。必须先验证BLE中央/外围同时连接、关闭后过期回退、弱定位不发送、断连停止、权限拒绝处理。GPS页当前可能仍显示“串口无有效数据”或外接首次定位统计，因为手机不伪造外接报文计数；以地图位置和串口PHONE GPS开关确认接入。

此版本没有BLE加密配对/设备白名单，P4手动开启时附近兼容客户端可能写入；只用于受控前台测试，用完关闭，不作为已完成的生产定位入口。正式发布前需设备授权/来源显示及双平台验证。
