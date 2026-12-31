// Shared settings navigation and Painter live in tf_page.cpp.
namespace sense=sensors;
constexpr uint32_t mint=0x72ffc0, sky=0x70d4ff;
enum class Panel { Both, Power, GPS, Signals, Gauge };
struct SensorView {
    sense::Detection d{};
    Panel panel{};
    sense::Gauge gauge{};
    int target=50;
    sense::Calibration confirm{};
    uint32_t confirm_at{};
    bool queued{},rejected{};
    uint32_t tick{}, last_sample{};
    uint16_t mv[32]{};
    unsigned used{}, group{};
    char strings[42][36]{};
    unsigned next{};
    template<class... Args> const char *fmt(const char *format,Args... args)
    {
        if (next>=42) return "--";
        auto &s=strings[next++];
        const int n=std::snprintf(s,sizeof(s),format,args...);
        return n>=0 && unsigned(n)<sizeof(s) ? s : "--";
    }
    const char *value(bool valid,double x,const char *format)
    {
        return valid && std::isfinite(x) ? fmt(format,x) : "--";
    }
};
SensorView *sensor_view;
bool sensor_failed;

void sensor_enter()
{
    trace::Scope op({"system","sensors","sensor_open"});
    if (sensor_view) return;
#ifdef P4_SIM
    sensor_view=new(std::nothrow) SensorView{};
#else
    void *mem=heap_caps_malloc(sizeof(SensorView),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if (mem && sense::detect_open(op.id())) sensor_view=new(mem) SensorView{};
    else heap_caps_free(mem);
#endif
    sensor_failed=!sensor_view;
    if (sensor_failed) op.result=ESP_ERR_INVALID_STATE;
    lv_obj_invalidate(page);
}
void sensor_leave()
{
    trace::Scope op({"system","sensors","sensor_close"});
#ifdef P4_SIM
    delete sensor_view;
#else
    sense::detect_close();
    sensor_view->~SensorView();
    heap_caps_free(sensor_view);
#endif
    sensor_view=nullptr;
}
bool recent_power(const sense::Detection &d)
{
    const auto age=d.now_ms-d.power.sample_ms;
    return d.power.state==sense::State::Fault && d.samples && d.failed_cycles==1 &&
           (d.power_error==ESP_ERR_NOT_FOUND || d.power_error==ESP_ERR_TIMEOUT) &&
           age>=0 && age<3000;
}

void sensor_poll()
{
    auto &v=*sensor_view;
    if (v.tick && lv_tick_elaps(v.tick)<1000) return;
    v.tick=lv_tick_get();
#ifndef P4_SIM
    sense::detect_read(v.d);
    v.gauge=sense::gauge();
    if (v.gauge.result || v.gauge.save_error) v.queued=false;
    if (v.confirm!=sense::Calibration::None && lv_tick_elaps(v.confirm_at)>8000)
        v.confirm=sense::Calibration::None;
    if (v.d.power.state!=sense::State::Valid) { if (!recent_power(v.d)) v.used=0; }
    else if (v.last_sample!=v.d.samples) {
        v.last_sample=v.d.samples;
        if (v.used==32) {
            for (int i=1;i<32;++i) v.mv[i-1]=v.mv[i];
            --v.used;
        }
        v.mv[v.used++]=uint16_t(v.d.power.values.volts*1000+0.5f);
    }
#endif
    lv_area_t area{247+content_dx,top+16,1010+content_dx,top+int(v.panel==Panel::Gauge?500:444)};
    lv_obj_invalidate_area(page,&area);
}
void sensor_click(int x,int y)
{
    auto &v=*sensor_view;
    using Action=sense::Calibration;
    if (v.panel==Panel::Power && x>=745 && x<859 && y>=17 && y<64) {
        v.panel=Panel::Gauge;
        v.target=v.gauge.percent>=0?v.gauge.percent:50;
        v.confirm=Action::None;
        v.rejected=false;
    } else if (v.panel==Panel::Gauge) {
        trace::Scope op({"system","sensors","sensor_tab"});
        if (x>=875 && x<1008 && y>=450 && y<510) v.panel=Panel::Power;
        else if (x>=740 && x<1000 && y>=134 && y<182) {
            constexpr int steps[]={-10,-1,1,10};
            v.target+=steps[(x-740)/65];
            if (v.target<0) v.target=0;
            if (v.target>100) v.target=100;
            v.confirm=Action::None;
        } else if (x>=740 && x<1000 && y>=190 && y<402 && (y-190)%53<46) {
            constexpr Action actions[]={Action::Percent,Action::Full,Action::Zero,Action::Defaults};
            const auto which=actions[(y-190)/53];
            v.rejected=false;
            if (v.confirm!=which || lv_tick_elaps(v.confirm_at)>8000) {
                v.confirm=which; v.confirm_at=lv_tick_get();
            } else {
#ifndef P4_SIM
                v.queued=sense::calibrate(which,v.target);
                v.rejected=!v.queued;
                if (v.queued) v.gauge.result=0;
#else
                v.rejected=true;
#endif
                v.confirm=Action::None;
            }
        } else return;
    } else if (x>=250 && x<1008 && y>=76 && y<438 && v.panel==Panel::Both) {
        trace::Scope op({"system","sensors","sensor_info"});
        v.panel=x<629 ? Panel::Power : Panel::GPS;
    } else if (v.panel==Panel::Signals && x>=870 && x<1008 && y>=138 && y<185 && v.d.fix.points>7) {
        trace::Scope op({"system","sensors","sensor_tab"});
        v.group=(v.group+1)%((v.d.fix.points+6)/7);
    } else if (x>=875 && x<1008 && y>=450 && y<510) {
        trace::Scope op({"system","sensors","sensor_info"});
        v.panel=v.panel==Panel::Both ? Panel::GPS : Panel::Both;
    } else if (x>=745 && x<859 && y>=17 && y<64 &&
               (v.panel==Panel::GPS || v.panel==Panel::Signals)) {
        trace::Scope op({"system","sensors","sensor_tab"});
        v.panel=v.panel==Panel::GPS ? Panel::Signals : Panel::GPS;
    } else if (x>=745 && x<865 && y>=450 && y<510) {
        trace::Scope op({"system","sensors","sensor_tab"});
        v.panel=v.panel==Panel::Power ? Panel::GPS : Panel::Power;
    } else return;
    lv_obj_invalidate(page);
}
void stroke(Painter &p,int x,int y,int u,int v,uint32_t color,int width=1)
{
    lv_draw_line_dsc_t line;
    lv_draw_line_dsc_init(&line);
    line.p1.x=x+p.dx; line.p1.y=top+y;
    line.p2.x=u+p.dx; line.p2.y=top+v;
    line.width=width;
    line.color=lv_color_hex(color);
    lv_draw_line(p.layer,&line);
}
void plot(Painter &p,const SensorView &v)
{
    if (v.used<2) return;
    int lo=v.mv[0], hi=lo;
    for (unsigned i=1;i<v.used;++i) {
        if (v.mv[i]<lo) lo=v.mv[i];
        if (v.mv[i]>hi) hi=v.mv[i];
    }
    int x=0,y=0;
    for (unsigned i=0;i<v.used;++i) {
        int u=450+int(i)*134/int(v.used-1);
        int w=181-(2*v.mv[i]-lo-hi)*30/(hi-lo+10);
        if (i) stroke(p,x,y,u,w,mint,2);
        x=u; y=w;
    }
    p.rect(x-5,y-5,11,11,6,0x238d73);
    p.rect(x-3,y-3,7,7,4,0xbbffdb);
}
void satellites(Painter &p,const sense::Fix &f)
{
    constexpr int cx=919,cy=184;
    for (int r:{56,36,16}) {
        lv_draw_arc_dsc_t a;
        lv_draw_arc_dsc_init(&a);
        a.center.x=cx+p.dx; a.center.y=cy+top;
        a.radius=r; a.width=1; a.start_angle=0; a.end_angle=360;
        a.color=lv_color_hex(0x397cb0);
        lv_draw_arc(p.layer,&a);
    }
    stroke(p,cx-61,cy,cx+61,cy,0x397cb0);
    stroke(p,cx,cy-61,cx,cy+61,0x397cb0);
    for (unsigned i=0;i<f.points;++i) {
        const auto &s=f.sky[i];
        const int r=(90-s.elevation)*56/90;
        const int x=cx+r*lv_trigo_sin(s.azimuth)/32768;
        const int y=cy-r*lv_trigo_cos(s.azimuth)/32768;
        p.rect(x-3,y-3,7,7,4,s.signal>=30 ? mint : s.signal ? aqua : muted);
    }
}
void row(Painter &p,int x,int y,const char *label,const char *value)
{
    p.text(x,y,label,0xb6c9e3);
    p.text(x+108,y,value,white,&settings_body,x+324);
}
const char *power_status(const sense::Detection &d)
{
    using S=sense::InaStage;
    if (d.power.state==sense::State::Valid) return "在线";
    if (!d.power_error) return "等待采集";
    if (d.stage==S::Identity) return "芯片标识不符";
    if (d.stage==S::Mode) return "采集模式不符";
    if (d.stage==S::Pins) return "引脚配置失败";
    if (d.power_error==ESP_ERR_NOT_FOUND)
        return d.stage==S::Register ? "寄存器无应答" : "地址无应答";
    if (d.lines==4) return "两线均低";
    if (d.lines==5) return "SCL 低电平";
    if (d.lines==6) return "SDA 低电平";
    return d.power_error==ESP_ERR_TIMEOUT ? "通信超时" : "采集不可用";
}
void paint_sensor(Painter &p)
{
    auto &v=*sensor_view;
    v.next=0;
    const auto &d=v.d;
    const bool held=recent_power(d);
    const auto &g=d.position.values;
    const auto &f=d.fix;
    const auto mask=d.position.valid;
    const bool ok=d.power.state==sense::State::Valid;
    const bool located=f.fixed && (mask&sense::Latitude);
    const bool display=ok || held;
    const int online=int(ok)+int(d.locked);
    p.text(252,28,"传感器检测",white,&settings_title);
    p.rect(412,36,9,9,5,online ? mint : muted);
    p.text(432,30,demo ? "模拟数据" : v.fmt("%d 台在线",online),online ? mint : muted);
    if (v.panel==Panel::GPS || v.panel==Panel::Signals) {
        p.rect(745,17,114,47,12,0x172b49,0x365071);
        p.button(766,30,v.panel==Panel::Signals?"定位详情":"卫星信号",sky);
    }
    if (v.panel==Panel::Power) {
        p.rect(745,17,114,47,12,0x172b49,0x365071);
        p.button(762,30,"电量校准",mint);
    }
    if (v.panel==Panel::Gauge) {
        const auto &b=v.gauge;
        const bool valid=b.percent>=0;
        p.rect(250,76,758,362,16,0x0d403b,0x385676,0x0c1c34);
        p.section(270,92,"电池管理");
        p.text(412,96,valid?v.fmt("%d%%   %d mAh",b.percent,b.remaining):"等待采集",mint);
        row(p,272,143,"设计容量","2550 mAh");
        row(p,272,178,"满充容量",b.full?v.fmt("%d mAh",b.full):"学习中");
        row(p,272,213,"健康度",b.health>=0?v.fmt("%d.%d%%",b.health/10,b.health%10):"学习中");
        row(p,272,248,"等效循环",v.fmt("%d.%d",b.cycles10/10,b.cycles10%10));
        row(p,272,283,"预计续航",valid && b.minutes>=0?v.fmt("%d h %02d min",b.minutes/60,b.minutes%60):"--");
        row(p,272,318,"校准电流",valid?v.fmt("%+d mA",b.milliamps):"--");
        row(p,272,353,"零点偏移",valid?v.fmt("%+d mA",b.zero):"--");
        p.text(272,393,b.learning?"正在学习放电容量":"正数放电，负数充电",muted);
        p.text(754,96,v.fmt("设定电量   %d%%",v.target),mint);
        const char *steps[]={"-10","-1","+1","+10"};
        const char *actions[]={"设定电量","满电校准","电流零点校准","恢复默认参数"};
        for (int i=0;i<4;++i) {
            p.rect(740+65*i,134,61,48,10,0x234664,0x4177a0);
            p.button(751+65*i,147,steps[i]);
            const bool pending=int(v.confirm)==i+1;
            p.rect(740,190+i*53,260,46,10,pending?0x82421c:0x183655,0x4177a0);
            p.button(773,202+i*53,pending?"再次点击确认":actions[i],pending?0xffdc94:white);
        }
        using A=sense::Calibration;
        const char *hint=v.confirm==A::Zero?"确认电池支路无电流，稳定至少 5 秒":
            v.confirm==A::Full?"仅在确认已充满时操作":
            v.confirm==A::Defaults?"清除校准和学习容量，保留累计循环":
            v.confirm==A::Percent?"请核对设定的百分比":
            b.save_error?"存储异常，请检查 NVS":v.rejected?"请求未提交，请重试":
            v.queued?"等待采样":b.result==-2?"零点不稳定或电流过大":
            b.result<0?"采样异常，未校准":b.result>0?"校准已保存":"校准仅影响电量估算";
        p.text(258,466,hint,b.save_error?0xffab65:mint);
        p.button(894,466,"返回详情",aqua);
        return;
    }
    const char *volt=v.value(display,d.last_volts,"%.3f V");
    const char *amp=v.value(display,d.last_amps*1000.0,"%+.2f mA");
    const char *watts=v.value(display,d.last_watts,"%+.3f W");
    const char *drop=v.value(display,d.shunt_mv,"%+.4f mV");
    const char *speed=v.value(mask&sense::Speed,g.speed_mps*3.6,"%.1f km/h");
    const char *alt=v.value(mask&sense::Altitude,g.altitude_m,"%.1f m");
    const char *hdop=v.value(f.gga_ms && located,f.hdop,"%.2f");
    const char *used=mask&sense::Satellites ? v.fmt("%u 颗",unsigned(g.satellites)) : "--";
    const char *status=located ? "已定位" : d.locked ? "未定位" : d.gps_error ? "离线" : "搜索中";
    if (v.panel==Panel::Both) {
        p.rect(250,76,372,362,16,0x0a493e,0x247365,0x0c1c34);
        p.rect(636,76,372,362,16,0x1b3476,0x3857a3,0x0c1c34);
        p.icon(271,97,LV_SYMBOL_CHARGE,mint);
        p.section(305,94,"供电电池");
        p.text(528,97,"INA226",mint);
        p.icon(657,97,LV_SYMBOL_GPS,sky);
        p.section(690,94,"卫星定位");
        p.text(918,97,"LC76G",sky);
        p.text(271,151,v.value(display,d.last_volts,"%.2f"),white,&settings_sensor);
        if (display) p.section(402,176,"V");
        if (held) p.text(272,215,v.fmt("上次读数 %lld ms",(long long)(d.now_ms-d.power.sample_ms)),0xffb178);
        else if (!ok) p.text(272,215,power_status(d),d.power_error?0xffb178:muted);
        plot(p,v);
        p.text(660,140,located && f.gsa_ms && f.dimension==3 ? "3D" :
               located && f.gsa_ms && f.dimension==2 ? "2D" : "--",white,&settings_sensor);
        p.text(661,209,status,located ? sky : muted);
        satellites(p,f);
        for (int x:{250,636}) {
            p.rect(x+1,246,370,1,0,0x315071);
            p.rect(x+17,391,338,1,0,0x315071);
            p.icon(x+337,403,LV_SYMBOL_RIGHT);
        }
        row(p,272,257,"电流",amp);
        row(p,272,291,"功率",watts);
        row(p,272,325,"分流电压",drop);
        row(p,272,359,"额定容量","2550 mAh");
        row(p,658,257,"参与定位",used);
        row(p,658,291,"速度",speed);
        row(p,658,325,"海拔",alt);
        row(p,658,359,"水平精度因子",hdop);
        p.text(270,403,"I2C   0x40    ·    SDA 51    SCL 52",muted);
        p.text(655,403,d.locked?v.fmt("UART   %d   ·   RX 4   TX 30",d.baud):"UART   --   ·   RX 4   TX 30",muted);
        p.text(255,468,"待接入",white);
        p.text(350,468,"温湿度      环境光      气压      姿态",muted);
        p.button(766,467,"电池详情",mint);
        p.button(901,467,"定位详情",sky);
        return;
    }
    const bool power=v.panel==Panel::Power;
    const auto accent=power ? mint : sky;
    p.rect(250,76,758,362,16,power ? 0x0d403b : 0x193265,0x385676,0x0c1c34);
    p.section(274,96,power ? "供电电池" : "卫星定位");
    p.text(423,100,power?"INA226":"LC76G",accent);
    p.text(848,100,power ? power_status(d) : status,power && d.power_error?0xffb178:accent);
    p.rect(270,136,716,1,0,0x395571);
    p.rect(631,156,1,258,0,0x395571);
    if (v.panel==Panel::Signals) {
        p.text(273,157,"GPS 卫星信号",sky);
        p.text(273,197,"可见卫星",muted);
        p.text(459,197,f.gsv_ms && f.visible>=0?v.fmt("%d 颗",f.visible):"--");
        p.text(273,238,"定位质量",muted);
        p.text(459,238,f.gga_ms && f.quality>=0?v.fmt("%d",f.quality):"--");
        p.text(273,279,"大地水准面差",muted);
        p.text(459,279,v.value(f.gga_ms && located,f.geoid,"%.1f m"));
        p.text(273,320,"数据年龄",muted);
        p.text(459,320,mask?v.fmt("%lld ms",(long long)(d.now_ms-d.position.sample_ms)):"--");
        p.text(273,361,"北京时间",muted);
        if (f.utc[0]) {
            const int hour=((f.utc[0]-'0')*10+f.utc[1]-'0'+8)%24;
            p.text(459,361,v.fmt("%02d%s",hour,f.utc+2));
        } else p.text(459,361,"--");
        p.text(652,154,"编号    方位    仰角    dB-Hz",sky);
        if (v.group*7>=f.points) v.group=0;
        if (f.points>7) p.text(888,154,v.fmt("下一组 %u/%u",v.group+1,(f.points+6)/7),aqua);
        if (!f.points) p.text(654,230,"等待 GPS 卫星报文",muted);
        for (unsigned i=0;i+v.group*7<f.points && i<7;++i) {
            const auto &s=f.sky[i+v.group*7];
            const int y=192+int(i)*33;
            p.text(652,y,v.fmt("%02u",unsigned(s.id)));
            p.text(710,y,v.fmt("%03u°",unsigned(s.azimuth)));
            p.text(766,y,v.fmt("%02u°",unsigned(s.elevation)));
            p.text(826,y,s.signal?v.fmt("%02u",unsigned(s.signal)):"--");
            p.rect(891,y+6,88,7,4,0x263d60);
            if (s.signal) p.rect(891,y+6,s.signal>55 ? 88 : int(s.signal)*88/55,7,4,sky);
        }
    } else if (power) {
        row(p,272,154,"电压",volt);
        row(p,272,193,"电流",amp);
        row(p,272,232,"功率",watts);
        row(p,272,271,"分流电压",drop);
        row(p,272,310,"最低 / 最高",d.samples?v.fmt("%.3f / %.3f V",d.min_v,d.max_v):"--");
        row(p,272,349,"额定参数","3.7 V  /  2550 mAh");
        row(p,272,388,"采样电阻","R010  /  10 mOhm");
        row(p,655,154,"通信地址","I2C   0x40");
        row(p,655,193,"引脚","SDA 51   SCL 52");
        row(p,655,232,"释放后电平",d.lines&4?v.fmt("SDA %d   SCL %d",d.lines&1,(d.lines>>1)&1):"--");
        row(p,655,271,"厂商 / 芯片",d.die || d.stage==sense::InaStage::Identity?v.fmt("%04X / %04X",unsigned(d.manufacturer),unsigned(d.die)):"--");
        row(p,655,310,"采样 / 失败",v.fmt("%u / %u",d.samples,d.failed_attempts));
        if (display) row(p,655,349,held?"上次读数":"数据年龄",v.fmt("%lld ms",(long long)(d.now_ms-d.power.sample_ms)));
        else {
            constexpr const char *stages[]={"--","引脚","起始","写地址","寄存器","重复起始","读地址","读取数据","停止","芯片校验","模式","完成"};
            row(p,655,349,"检测阶段",d.lines?v.fmt("%s  0x%02X",stages[unsigned(d.stage)],unsigned(d.reg_index)):stages[unsigned(d.stage)]);
        }
        row(p,655,388,"错误码",v.fmt("0x%X",unsigned(d.power_error)));
    } else {
        row(p,272,154,"纬度",v.value(mask&sense::Latitude,g.latitude_e7/1e7,"%.7f"));
        row(p,272,193,"经度",v.value(mask&sense::Longitude,g.longitude_e7/1e7,"%.7f"));
        row(p,272,232,"海拔",alt);
        row(p,272,271,"速度",speed);
        row(p,272,310,"航向",v.value(mask&sense::Course,g.course_deg,"%.1f°"));
        row(p,272,349,"日期 UTC",f.date[0]?f.date:"--");
        row(p,272,388,"时间 UTC",f.utc[0]?f.utc:"--");
        row(p,655,154,"串口 RX4",d.baud?v.fmt("%s%d  8N1",d.locked?"":"探测 ",d.baud):"--");
        row(p,655,193,"参与定位",used);
        row(p,655,232,"GPS 可见",f.gsv_ms && f.visible>=0?v.fmt("%d 颗",f.visible):"--");
        row(p,655,271,"HDOP",hdop);
        row(p,655,310,"PDOP / VDOP",f.gsa_ms && std::isfinite(f.pdop) && std::isfinite(f.vdop) ?
            v.fmt("%.2f / %.2f",f.pdop,f.vdop):"--");
        row(p,655,349,"报文 / 丢弃",v.fmt("%u / %u",d.frames,d.rejected));
        row(p,655,388,"错误码",v.fmt("0x%X",unsigned(d.gps_error)));
    }
    p.hint(265,469,power ? (d.recovered?v.fmt("重试恢复 %u 次",d.recovered):"正数放电，负数充电") : "仅接收，TX 30 未启用");
    if (power && (ok || d.stage==sense::InaStage::Mode))
        p.text(504,467,v.fmt("配置寄存器 0x%04X",unsigned(d.config)),muted);
    p.button(766,467,power?"卫星定位":"供电电池",accent);
    p.button(886,467,"返回概览",aqua);
}
