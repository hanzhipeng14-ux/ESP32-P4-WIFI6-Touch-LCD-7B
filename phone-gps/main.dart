import 'dart:async';
import 'dart:typed_data';
import 'package:flutter/material.dart';
import 'package:flutter_blue_plus/flutter_blue_plus.dart';
import 'package:geolocator/geolocator.dart';
import 'package:permission_handler/permission_handler.dart';
void main()=>runApp(const MaterialApp(home:Sender()));
class Sender extends StatefulWidget {const Sender({super.key});@override State<Sender> createState()=>_SenderState();}
class _SenderState extends State<Sender> with WidgetsBindingObserver {
 static final service=Guid('c35a1000-54d1-4895-9b26-6788e6a42110');
 String status='在P4 GPS页打开手机GPS，然后扫描。只支持前台运行。';
 List<ScanResult> devices=[];StreamSubscription? scan,positions,connection;
 BluetoothDevice? device;BluetoothCharacteristic? target;bool sending=false,busy=false;int sequence=0;DateTime last=DateTime(2000);
 void say(String s){if(mounted)setState(()=>status=s);}
 @override void initState(){super.initState();WidgetsBinding.instance.addObserver(this);}
 @override void didChangeAppLifecycleState(AppLifecycleState s){if(s!=AppLifecycleState.resumed)stop();}
 Future<void> stop() async {await positions?.cancel();positions=null;await scan?.cancel();scan=null;await FlutterBluePlus.stopScan();await connection?.cancel();connection=null;await device?.disconnect();device=null;target=null;say('已停止发送');}
 Future<void> search() async {try{await stop();await [Permission.bluetoothScan,Permission.bluetoothConnect,Permission.locationWhenInUse].request();scan=FlutterBluePlus.onScanResults.listen((v){if(mounted)setState(()=>devices=v);});await FlutterBluePlus.startScan(withServices:[service],timeout:const Duration(seconds:10));say('选择你的P4，确认设备后才发送位置');}catch(e){say('$e');}}
 Future<void> connect(BluetoothDevice d) async {if(busy)return;busy=true;try{
 await FlutterBluePlus.stopScan();await d.connect(timeout:const Duration(seconds:15));device=d;
 connection=d.connectionState.listen((s){if(s==BluetoothConnectionState.disconnected){positions?.cancel();positions=null;target=null;say('蓝牙断开，定位发送已停止');}});
 for(final s in await d.discoverServices()){if(s.uuid==service){for(final c in s.characteristics){if(c.uuid==Guid('c35a1001-54d1-4895-9b26-6788e6a42110'))target=c;}}}
 if(target==null)throw Exception('未找到定位写入服务');
 if(!await Geolocator.isLocationServiceEnabled())throw Exception('请开启手机定位服务');
 var p=await Geolocator.checkPermission();if(p==LocationPermission.denied)p=await Geolocator.requestPermission();if(p==LocationPermission.denied||p==LocationPermission.deniedForever)throw Exception('需要前台精确定位权限');
 positions=Geolocator.getPositionStream(locationSettings:const LocationSettings(accuracy:LocationAccuracy.best,distanceFilter:0)).listen(send,onError:(e)=>say('定位失败 $e'));say('连接成功，等待手机有效定位');
 }catch(e){await stop();say('$e');}finally{busy=false;}}
 Future<void> send(Position p) async {final now=DateTime.now();final age=now.difference(p.timestamp).inMilliseconds;if(sending||now.difference(last).inMilliseconds<900||age<0||age>2000||!p.accuracy.isFinite||p.accuracy<=0||p.accuracy>50||target==null)return;
 sending=true;try{final b=ByteData(20);b.setUint8(0,0x50);b.setUint8(1,1);b.setInt32(2,(p.latitude*1e7).round(),Endian.little);b.setInt32(6,(p.longitude*1e7).round(),Endian.little);b.setUint16(10,((p.speed.isFinite&&p.speed>=0?p.speed:0)*100).round().clamp(0,10000),Endian.little);b.setUint16(12,p.heading.isFinite&&p.heading>=0?(p.heading*100).round().clamp(0,35999):65535,Endian.little);b.setUint16(14,(p.accuracy*100).round().clamp(1,5000),Endian.little);b.setUint16(16,age,Endian.little);b.setUint16(18,sequence++&65535,Endian.little);await target!.write(b.buffer.asUint8List(),withoutResponse:false);last=now;say('发送成功：精度 ${p.accuracy.toStringAsFixed(1)}m，序号 ${sequence}');}catch(e){say('发送失败 $e');}finally{sending=false;}}
 @override void dispose(){WidgetsBinding.instance.removeObserver(this);stop();super.dispose();}
 @override Widget build(BuildContext c)=>Scaffold(appBar:AppBar(title:const Text('P4 手机定位')),body:ListView(padding:const EdgeInsets.all(20),children:[Text(status),const SizedBox(height:20),ElevatedButton(onPressed:busy?null:search,child:const Text('扫描P4')),OutlinedButton(onPressed:stop,child:const Text('停止并断开')),const Text('位置仅经蓝牙发送到所选P4，不上传云端。离开应用即停止；精度差于50m不发送。'),...devices.map((r)=>ListTile(title:Text(r.device.platformName.isEmpty?'P4定位服务':r.device.platformName),subtitle:Text(r.device.remoteId.toString()),onTap:()=>connect(r.device)))]));
}
