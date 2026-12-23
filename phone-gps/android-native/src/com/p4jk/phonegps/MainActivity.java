package com.p4jk.phonegps;
import android.Manifest;
import android.app.Activity;
import android.os.*;
import android.content.*;
import android.content.pm.PackageManager;
import android.bluetooth.*;
import android.bluetooth.le.*;
import android.location.*;
import android.provider.Settings;
import android.widget.*;

import java.util.*;
public class MainActivity extends Activity {
 final UUID SERVICE=UUID.fromString("c35a1000-54d1-4895-9b26-6788e6a42110"),CHR=UUID.fromString("c35a1001-54d1-4895-9b26-6788e6a42110");
 final Handler ui=new Handler(Looper.getMainLooper());
 TextView state;LinearLayout results;BluetoothAdapter adapter;BluetoothLeScanner scanner;BluetoothGatt gatt;BluetoothGattCharacteristic characteristic;LocationManager locations;
 final HashSet<String> seen=new HashSet<>(); boolean scanning=false,writing=false,foreground=true;int scanCount=0;long lastSend=0;int seq=0;
 boolean autoSearch=false,autoPending=false;BluetoothDevice autoBest;int autoRssi=Integer.MIN_VALUE;
 void message(String s){ui.post(()->state.setText(s));}
 @Override public void onCreate(Bundle b){super.onCreate(b);LinearLayout root=new LinearLayout(this);root.setOrientation(1);root.setPadding(24,36,24,24);root.setFitsSystemWindows(true);ScrollView scroll=new ScrollView(this);scroll.addView(root);setContentView(scroll);
 TextView title=new TextView(this);title.setText("P4 手机GPS · 安卓测试版");title.setTextSize(25);root.addView(title);state=new TextView(this);state.setTextSize(18);state.setText("先在P4的设置或地图页开启“手机GPS”，再扫描。无需到系统蓝牙页面配对。");root.addView(state);
 Button scan=new Button(this);scan.setText("扫描P4");scan.setOnClickListener(v->startScan(false));root.addView(scan);Button auto=new Button(this);auto.setText("自动搜索P4并开始发送");auto.setOnClickListener(v->startScan(true));root.addView(auto);Button stop=new Button(this);stop.setText("停止定位并断开");stop.setOnClickListener(v->{stop();message("已停止，P4将在超时后使用外接GPS");});root.addView(stop);
 Button settings=new Button(this);settings.setText("打开手机定位设置");settings.setOnClickListener(v->startActivity(new Intent(Settings.ACTION_LOCATION_SOURCE_SETTINGS)));root.addView(settings);
 TextView hint=new TextView(this);hint.setText("位置仅通过蓝牙发送到你选择的P4，不上传网络。需允许精确定位和附近设备。连接成功后可锁屏或切换应用；通知栏可停止定位。精度差于50米或超过2秒的定位不会发送。");root.addView(hint);results=new LinearLayout(this);results.setOrientation(1);root.addView(results);
 BluetoothManager bm=(BluetoothManager)getSystemService(BLUETOOTH_SERVICE);adapter=bm==null?null:bm.getAdapter();locations=(LocationManager)getSystemService(LOCATION_SERVICE);
 }
 boolean permissions(){ArrayList<String> list=new ArrayList<>();if(Build.VERSION.SDK_INT>=31){list.add(Manifest.permission.BLUETOOTH_SCAN);list.add(Manifest.permission.BLUETOOTH_CONNECT);}if(Build.VERSION.SDK_INT>=33)list.add(Manifest.permission.POST_NOTIFICATIONS);list.add(Manifest.permission.ACCESS_FINE_LOCATION);list.add(Manifest.permission.ACCESS_COARSE_LOCATION);ArrayList<String> missing=new ArrayList<>();for(String p:list)if(checkSelfPermission(p)!=PackageManager.PERMISSION_GRANTED)missing.add(p);if(!missing.isEmpty()){requestPermissions(missing.toArray(new String[0]),7);return false;}return true;}
 @Override public void onRequestPermissionsResult(int request,String[] p,int[] grants){super.onRequestPermissionsResult(request,p,grants);message("权限已处理，请确认已允许精确定位与附近设备，再点击扫描。");}
 void startScan(boolean auto){if(!permissions()){return;}stop();autoSearch=auto;autoPending=false;autoBest=null;autoRssi=Integer.MIN_VALUE;if(adapter==null||!adapter.isEnabled()){autoSearch=false;message("请先开启手机蓝牙");return;}if(!locations.isProviderEnabled(LocationManager.GPS_PROVIDER)){autoSearch=false;message("请先开启手机定位");return;}results.removeAllViews();seen.clear();scanCount=0;scanner=adapter.getBluetoothLeScanner();if(scanner==null){autoSearch=false;message("蓝牙扫描不可用");return;}try{scanning=true;scanner.startScan(null,new ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build(),scanCallback);message(auto?"自动搜索中：找到P4后自动连接并开始发送定位":"扫描中：请在P4打开手机GPS接收开关");ui.postDelayed(stopScan,12000);}catch(Exception e){autoSearch=false;message("扫描失败："+e.getMessage());}}
 final Runnable stopScan=()->{boolean was=scanning;try{if(scanner!=null&&scanning)scanner.stopScan(MainActivity.this.scanCallback);}catch(Exception ignored){}scanning=false;if(autoSearch&&!autoPending&&was){autoSearch=false;message("自动搜索未找到P4，请确认P4已打开手机GPS接收开关后重试");}};
 final Runnable autoConnect=()->{if(!autoSearch||autoBest==null)return;autoPending=true;BluetoothDevice d=autoBest;autoBest=null;stopScan.run();autoSearch=false;autoPending=false;connect(d);};
 final ScanCallback scanCallback=new ScanCallback(){@Override public void onScanResult(int t,ScanResult r){ui.post(()->{String address=r.getDevice().getAddress();if(!seen.add(address))return;String name;try{name=r.getDevice().getName();}catch(Exception e){name=null;}ScanRecord record=r.getScanRecord();if((name==null||name.isEmpty())&&record!=null)name=record.getDeviceName();boolean uuid=record!=null&&record.getServiceUuids()!=null&&record.getServiceUuids().contains(new ParcelUuid(SERVICE));boolean named=name!=null&&name.toUpperCase(Locale.ROOT).startsWith("P4");scanCount++;message("扫描到 "+scanCount+" 个蓝牙设备；匹配P4后显示在下方");if(!uuid&&!named)return;Button button=new Button(MainActivity.this);button.setText((name==null?"P4定位服务":name)+"\n"+address+" · "+r.getRssi()+" dBm");button.setOnClickListener(v->connect(r.getDevice()));results.addView(button);if(autoSearch){if(r.getRssi()>autoRssi){autoRssi=r.getRssi();autoBest=r.getDevice();}ui.removeCallbacks(autoConnect);ui.postDelayed(autoConnect,1500);message("已发现P4："+(name==null?"P4定位服务":name)+"，即将自动连接");return;}message("已发现P4："+(name==null?"P4定位服务":name)+"，可点击下方设备连接");});}@Override public void onScanFailed(int code){autoSearch=false;message("扫描失败代码 "+code);}};
 void connect(BluetoothDevice d){stopScan.run();if(!permissions())return;try{Intent service=new Intent(this,GpsService.class).setAction("START").putExtra("address",d.getAddress());pendingStart=true;startForegroundService(service);message("后台定位服务启动中…");}catch(Exception e){message("启动失败："+e.getMessage());}}
 void stop(){ui.removeCallbacks(autoConnect);ui.removeCallbacks(stopScan);autoSearch=false;autoPending=false;stopScan.run();stopService(new Intent(this,GpsService.class));}
 final Runnable refresh=new Runnable(){public void run(){if(GpsService.running)state.setText(GpsService.status+"\n可锁屏或切换应用，通知栏可停止");else if(wasRunning||pendingStart){state.setText(GpsService.status);pendingStart=false;}wasRunning=GpsService.running;ui.postDelayed(this,1000);}};boolean wasRunning=false,pendingStart=false;
 @Override protected void onResume(){super.onResume();ui.post(refresh);}
 @Override protected void onPause(){ui.removeCallbacks(refresh);ui.removeCallbacks(autoConnect);ui.removeCallbacks(stopScan);autoSearch=false;stopScan.run();super.onPause();}
 @Override protected void onDestroy(){ui.removeCallbacks(refresh);super.onDestroy();}
}
