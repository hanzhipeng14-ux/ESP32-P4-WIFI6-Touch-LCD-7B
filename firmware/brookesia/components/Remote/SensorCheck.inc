#include "driver/i2c_master.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "esp_rom_sys.h"
#include "nvs.h"
#include <cmath>
#include <cstdlib>
#include <ctime>

namespace diagnostics {
struct Fix { double lat{},lon{},speed{-1},course{-1},accuracy{-1}; int64_t stamp{}; };
struct BarometerSample {
    double pressure{},temperature{},altitude{},relativeAltitude{},verticalSpeed{},grade{};
    double referencePressure{},gnssAltitude{};
    uint32_t rawPressure{},rawTemperature{};
    int64_t uptimeMs{},utcEpoch{};
    bool hasGrade{},referenceCalibrated{},hasGnssAltitude{};
};
struct GpsSat {
    unsigned char visible[5]{},used[5]{};
    unsigned char ggaUsed{},ggaQuality{};
    double hdop{-1};
    int baud{};
    char lastReply[72]{};
    bool gsvSeen{};
};
struct Snapshot { char row[7][192]; char detail[100]; Fix fix; int64_t stamp{}; GpsSat gps{}; bool hasAltitude{}; bool altitudeCalibrated{}; double altitude{}; };
static std::atomic<bool> tracking{};
static Snapshot latest{};
static portMUX_TYPE guard=portMUX_INITIALIZER_UNLOCKED;
static std::atomic<bool> wanted{}, running{}, retry{}, enableWire{}, calibrating{}, detecting{};
static std::atomic<unsigned> rounds{};
static void waitMs(unsigned ms){vTaskDelay(pdMS_TO_TICKS(ms)+1);}
static int le(const uint8_t *p){return p[0]+256*p[1];}
static int be(const uint8_t *p){return p[1]+256*p[0];}
}
namespace cruise {
diagnostics::Fix selectFix(diagnostics::Fix onboard);
int appendBarometer(const diagnostics::BarometerSample &sample,const diagnostics::Fix &fix);
}
namespace diagnostics {
struct Device {
    i2c_master_dev_handle_t h{};
    esp_err_t status=ESP_ERR_INVALID_STATE;
    Device(i2c_master_bus_handle_t bus,int addr){
        if(!bus) return;
        status=i2c_master_probe(bus,addr,40);
        if(status!=ESP_OK) return;
        i2c_device_config_t cfg{};
        cfg.dev_addr_length=I2C_ADDR_BIT_LEN_7;
        cfg.device_address=addr;
        cfg.scl_speed_hz=100000;
        cfg.scl_wait_us=15000;
        status=i2c_master_bus_add_device(bus,&cfg,&h);
    }
    ~Device(){if(h)i2c_master_bus_rm_device(h);}
    bool read(uint8_t reg,uint8_t *out,size_t n){
        return h && i2c_master_transmit_receive(h,&reg,1,out,n,50)==ESP_OK;
    }
    bool set(uint8_t reg,uint8_t v){
        uint8_t b[]={reg,v};
        return h && i2c_master_transmit(h,b,2,50)==ESP_OK;
    }
    bool ready(char *s){
        if(h){strcpy(s,"通信或数据异常");return true;}
        strcpy(s,status==ESP_ERR_NOT_FOUND?"未响应":status==ESP_ERR_INVALID_STATE?"总线不可用":"总线异常");
        return false;
    }
};
// GPIO47/46 belong exclusively to the sensor task. Do not route external
// reads through the I2C1 RX interrupt. A high level releases an open drain.
struct ExternalBus {
    static constexpr auto sda=GPIO_NUM_47,scl=GPIO_NUM_46;
    bool enabled=false;
    int64_t deadline=0;
    const char *fault="not initialized";
    static void pause(){esp_rom_delay_us(10);}
    static void data(bool high){gpio_set_level(sda,high);pause();}
    static void low(){gpio_set_level(scl,0);pause();}
    bool high(){
        gpio_set_level(scl,1);
        while(!gpio_get_level(scl)){
            if(esp_timer_get_time()>=deadline){fault="SCL timeout";return false;}
            esp_rom_delay_us(5);
        }
        pause();return true;
    }
    bool begin(){
        gpio_config_t c{};
        c.pin_bit_mask=(1ULL<<sda)|(1ULL<<scl);
        c.mode=GPIO_MODE_INPUT_OUTPUT_OD;
        c.pull_up_en=GPIO_PULLUP_ENABLE;
        gpio_set_level(sda,1);gpio_set_level(scl,1);
        enabled=gpio_config(&c)==ESP_OK;
        if(enabled)fault="ready";
        printf("[P4-I2C] SDA47=%d SCL46=%d %s\n",gpio_get_level(sda),gpio_get_level(scl),fault);
        return enabled;
    }
    ~ExternalBus(){
        if(enabled){gpio_reset_pin(sda);gpio_reset_pin(scl);}
    }
    bool stop(){
        low();data(false);
        bool ok=high();
        data(true);
        if(ok&&!gpio_get_level(sda)){fault="SDA stuck";return false;}
        return ok;
    }
    bool start(){
        data(true);
        if(!high())return false;
        if(!gpio_get_level(sda)){fault="SDA stuck";return false;}
        data(false);low();return true;
    }
    bool send(uint8_t v){
        for(int bit=7;bit>=0;--bit){
            data((v>>bit)&1);
            if(!high())return false;
            low();
        }
        data(true);
        if(!high())return false;
        bool ack=!gpio_get_level(sda);
        low();
        if(!ack)fault="NACK";
        return ack;
    }
    bool receive(uint8_t &v,bool last){
        data(true);v=0;
        for(int i=0;i<8;i++){
            if(!high())return false;
            v=uint8_t((v<<1)|gpio_get_level(sda));low();
        }
        data(last);
        if(!high())return false;
        low();data(true);return true;
    }
    bool transfer(uint8_t addr,const uint8_t *tx,size_t n,uint8_t *rx,size_t m){
        if(!enabled&&!begin())return false;
        deadline=esp_timer_get_time()+20000;
        data(true);
        if(!high())return false;
        if(!gpio_get_level(sda)){
            for(int i=0;i<9&&!gpio_get_level(sda);i++){
                low();if(!high())return false;
            }
            if(!stop())return false;
        }
        bool ok=true;
        if(n){
            ok=start()&&send(addr<<1);
            for(size_t i=0;ok&&i<n;i++)ok=send(tx[i]);
        }
        if(ok&&m){
            ok=start()&&send((addr<<1)|1);
            for(size_t i=0;ok&&i<m;i++)ok=receive(rx[i],i+1==m);
        }
        return stop()&&ok;
    }
};
struct ExternalDevice {
    ExternalBus &bus;
    uint8_t addr;
    int64_t next=0;
    bool online=false;
    bool due(bool force)const{return force||esp_timer_get_time()>=next;}
    bool io(const uint8_t *tx,size_t n,uint8_t *rx,size_t m){
        if(bus.transfer(addr,tx,n,rx,m)){
            online=true;next=0;return true;
        }
        printf("[P4-I2C] addr=0x%02X reg=0x%02X rx=%u %s SDA=%d SCL=%d\n",
            unsigned(addr),n?unsigned(tx[0]):0u,unsigned(m),bus.fault,
            gpio_get_level(bus.sda),gpio_get_level(bus.scl));
        next=esp_timer_get_time()+(online?1000000LL:30000000LL);
        online=false;return false;
    }
    bool read(uint8_t reg,uint8_t *out,size_t len){return io(&reg,1,out,len);}
    bool set(uint8_t reg,uint8_t value){
        uint8_t tx[]={reg,value};
        return io(tx,2,nullptr,0);
    }
};
static bool heading(ExternalDevice &d,char *s,bool force){
    uint8_t ids[4],mode,b[6],cal,sys;
    bool announce=force||!d.online;
    if(!d.read(0,ids,sizeof ids))return false;
    bool idsMatch=ids[0]==0xa0&&ids[1]==0xfb&&ids[2]==0x32&&ids[3]==0x0f;
    if(announce||!idsMatch)
        printf("[BNO055] addr=0x%02X IDs expected=A0/FB/32/0F actual=%02X/%02X/%02X/%02X\n",
            unsigned(d.addr),unsigned(ids[0]),unsigned(ids[1]),unsigned(ids[2]),unsigned(ids[3]));
    if(!idsMatch){
        snprintf(s,100,"地址%02X ID期望A0/FB/32/0F 实测%02X/%02X/%02X/%02X",
            unsigned(d.addr),unsigned(ids[0]),unsigned(ids[1]),unsigned(ids[2]),unsigned(ids[3]));
        d.online=false;d.next=esp_timer_get_time()+30000000LL;return false;
    }
    if(!d.read(0x3d,&mode,1))return false;
    if(mode!=12){
        printf("[BNO055] mode=%u -> NDOF\n",unsigned(mode));
        if(!d.set(0x3d,0))return false;
        waitMs(25);
        if(!d.set(0x3d,12))return false;
        waitMs(50);
        announce=true;
    }
    if(!d.read(0x39,&sys,1))return false;
    if(sys!=5){
        uint8_t err=0;
        if(d.read(0x3a,&err,1)){
            printf("[BNO055] SYS_STATUS=%u SYS_ERR=%u\n",unsigned(sys),unsigned(err));
            d.next=esp_timer_get_time()+(sys==1?30000000LL:1000000LL);
        }
        return false;
    }
    if(!d.read(0x35,&cal,1)||!d.read(0x1a,b,6))return false;
    if(announce)printf("[BNO055] online addr=0x%02X calibration=0x%02X\n",unsigned(d.addr),unsigned(cal));
    if(calibrating){
        snprintf(s,100,"系统%d 陀螺%d 加速%d 磁%d",cal>>6,(cal>>4)&3,(cal>>2)&3,cal&3);
    }else{
        snprintf(s,100,"%.1f°  横滚%.0f°  俯仰%.0f° %s",le(b)/16.,int16_t(le(b+2))/16.,int16_t(le(b+4))/16.,cal==255?"":"待校准");
    }
    return true;
}
static bool pressure(Device &d,char *s,BarometerSample &sample){
    uint8_t id,c[21],b[6],status;
    if(!d.ready(s))return false;
    if(!d.read(0,&id,1)){strcpy(s,"BMP390 读取失败");return false;}
    if(id!=0x60&&id!=0x50){strcpy(s,"型号不符");return false;}
    if(!d.read(0x31,c,21)||!d.set(0x1b,0x13)){strcpy(s,"BMP390 校准读取失败");return false;}
    waitMs(50);
    if(!d.read(3,&status,1)||(status&0x60)!=0x60||!d.read(4,b,6)){
        strcpy(s,"BMP390 测量未就绪");return false;
    }
    auto signed16=[&](int i){return int16_t(le(c+i));};
    auto signed8=[&](int i){return int8_t(c[i]);};
    uint32_t rawPressure=uint32_t(le(b))+65536u*b[2];
    uint32_t rawTemperature=uint32_t(le(b+3))+65536u*b[5];
    double delta=rawTemperature-256.*le(c);
    double tLin=delta*(le(c+2)*0x1p-30+delta*signed8(4)*0x1p-48);
    double temperature=tLin*0.00390625;
    double offset=8.*le(c+11)+tLin*(le(c+13)*0x1p-6+tLin*(signed8(15)*0x1p-8+tLin*signed8(16)*0x1p-15));
    double gain=(signed16(5)-16384)*0x1p-20+tLin*((signed16(7)-16384)*0x1p-29+tLin*(signed8(9)*0x1p-32+tLin*signed8(10)*0x1p-37));
    double x=rawPressure;
    double p=(offset+x*(gain+x*((signed16(17)+tLin*signed8(19))*0x1p-48+x*signed8(20)*0x1p-65)))/100.;
    if(p<300||p>1250||!std::isfinite(temperature)){strcpy(s,"BMP390 补偿数据异常");return false;}
    sample.pressure=p;
    sample.temperature=temperature;
    sample.rawPressure=rawPressure;
    sample.rawTemperature=rawTemperature;
    snprintf(s,192,"%.2f hPa\n%.1f °C P%u T%u",p,temperature,
        unsigned(rawPressure),unsigned(rawTemperature));
    return true;
}
static void cabin(ExternalDevice &d,char *s){
    uint8_t cmd=0xfd,b[6];
    if(!d.io(&cmd,1,nullptr,0))return;
    waitMs(12);
    if(!d.io(nullptr,0,b,6))return;
    for(int i=0;i<6;i+=3){
        uint8_t crc=255;
        for(int j=i;j<i+2;j++){
            crc^=b[j];
            for(int k=0;k<8;k++)crc=(crc<<1)^((crc&128)?0x31:0);
        }
        if(crc!=b[i+2]){strcpy(s,"校验失败");return;}
    }
    snprintf(s,100,"%.1f °C    湿度 %.0f%%",-45+175.*be(b)/65535,std::clamp(-6+125.*be(b+3)/65535,0.,100.));
}
static void light(ExternalDevice &d,char *s){
    uint8_t b[2],als[2],white[2],interrupt[2],cfg[]={0,0,0x18};
    if(!d.read(0,b,2)){
        snprintf(s,192,"VEML7700 配置读取失败\n总线状态：%s",d.bus.fault);
        return;
    }
    if(le(b)!=0x1800){
        if(!d.io(cfg,3,nullptr,0)){
            snprintf(s,192,"VEML7700 配置写入失败\n总线状态：%s",d.bus.fault);
            return;
        }
        waitMs(200);
        if(!d.read(0,b,2)){
            snprintf(s,192,"VEML7700 配置回读失败\n总线状态：%s",d.bus.fault);
            return;
        }
        if(le(b)!=0x1800){
            snprintf(s,192,"VEML7700 配置未生效\n读回：0x%04X",static_cast<unsigned>(le(b)));
            return;
        }
    }
    if(!d.read(4,als,2)){
        snprintf(s,192,"ALS 数据读取失败\n总线状态：%s",d.bus.fault);
        return;
    }
    if(!d.read(5,white,2)){
        snprintf(s,192,"WHITE 数据读取失败\n总线状态：%s",d.bus.fault);
        return;
    }
    if(!d.read(6,interrupt,2)){
        snprintf(s,192,"中断状态读取失败\n总线状态：%s",d.bus.fault);
        return;
    }
    const int alsValue=le(als),whiteValue=le(white),configValue=le(b),interruptValue=le(interrupt);
    if(alsValue==65535){
        snprintf(s,192,"照度：超量程\nALS 原始：%u\nWHITE 原始：%u%s\n配置：0x%04X 中断：0x%04X",
            static_cast<unsigned>(alsValue),static_cast<unsigned>(whiteValue),
            whiteValue==65535?"（饱和）":"",
            static_cast<unsigned>(configValue),static_cast<unsigned>(interruptValue));
    }else{
        snprintf(s,192,"照度：%.1f lx\nALS 原始：%u\nWHITE 原始：%u%s\n配置：0x%04X 中断：0x%04X",
            alsValue*0.4608,static_cast<unsigned>(alsValue),static_cast<unsigned>(whiteValue),
            whiteValue==65535?"（饱和）":"",
            static_cast<unsigned>(configValue),static_cast<unsigned>(interruptValue));
    }
}
static void power(ExternalDevice &d,char *s){
    uint8_t b[2],v[2];
    if(!d.read(0xfe,b,2)||be(b)!=0x5449||!d.read(0xff,b,2)||(be(b)>>4)!=0x226)return;
    if(!d.read(2,v,2)||!d.read(1,b,2))return;
    // Existing battery board uses a 10 milliohm shunt.
    snprintf(s,100,"%.3f V    %+.3f A",be(v)*0.00125,-int16_t(be(b))*0.00025);
}
// Single externally powered DS18B20. Only enable after confirming GPIO29 is free.
namespace wire {
constexpr auto pin=GPIO_NUM_29;
static portMUX_TYPE timing=portMUX_INITIALIZER_UNLOCKED;
static bool reset(){
    gpio_set_level(pin,0);esp_rom_delay_us(490);
    portENTER_CRITICAL(&timing);
    gpio_set_level(pin,1);esp_rom_delay_us(68);
    bool present=!gpio_get_level(pin);
    portEXIT_CRITICAL(&timing);
    esp_rom_delay_us(430);
    return present&&gpio_get_level(pin);
}
static void send(uint8_t data){
    for(int i=0;i<8;i++,data>>=1){
        portENTER_CRITICAL(&timing);
        gpio_set_level(pin,0);esp_rom_delay_us(data&1?5:62);
        gpio_set_level(pin,1);
        portEXIT_CRITICAL(&timing);
        esp_rom_delay_us(data&1?65:8);
    }
}
static uint8_t receive(){
    uint8_t v=0;
    for(int i=0;i<8;i++){
        portENTER_CRITICAL(&timing);
        gpio_set_level(pin,0);esp_rom_delay_us(2);
        gpio_set_level(pin,1);esp_rom_delay_us(10);
        v|=gpio_get_level(pin)<<i;
        portEXIT_CRITICAL(&timing);
        esp_rom_delay_us(55);
    }
    return v;
}
static bool start(){
    if(!reset())return false;
    send(0xcc);send(0x44);return true;
}
static void finish(char *s){
    if(!reset()){strcpy(s,"未响应");return;}
    send(0xcc);send(0xbe);
    uint8_t b[9],crc=0;
    for(auto &v:b){
        v=receive();crc^=v;
        for(int k=0;k<8;k++)crc=(crc>>1)^((crc&1)?0x8c:0);
    }
    double t=int16_t(le(b))/16.;
    if(crc||b[5]!=255||t< -55||t>125)strcpy(s,"校验失败");
    else snprintf(s,100,"%.1f °C",t);
}
}
static portMUX_TYPE gpsCmdGuard=portMUX_INITIALIZER_UNLOCKED;
static char gpsCmdBuf[96]{};
static std::atomic<bool> gpsCmdReady{};
// 详情页设置的 GPS 频率与波特率，掉电保存到 NVS，地图按该频率刷新。
static std::atomic<int> gpsRateMs{100};
static std::atomic<int> gpsBaud{115200};
static void gpsSettingsSave(){
    nvs_handle_t h{};
    if(nvs_open("cruise",NVS_READWRITE,&h)!=ESP_OK)return;
    nvs_set_i32(h,"gpsRate",gpsRateMs.load());
    nvs_set_i32(h,"gpsBaud",gpsBaud.load());
    nvs_commit(h);
    nvs_close(h);
}
static void gpsSettingsLoad(){
    nvs_handle_t h{};
    if(nvs_open("cruise",NVS_READWRITE,&h)!=ESP_OK)return;
    int32_t r=0,b=0;
    if(nvs_get_i32(h,"gpsRate",&r)==ESP_OK&&(r==100||r==200||r==1000))gpsRateMs.store(r);
    if(nvs_get_i32(h,"gpsBaud",&b)==ESP_OK&&(b==4800||b==9600||b==38400||b==115200))gpsBaud.store(b);
    nvs_close(h);
}
// 定位数据有效窗口随 GPS 频率自适应：10Hz 约 1.5 秒，1Hz 3.5 秒。
static int64_t gpsFreshUs(){
    int64_t w=int64_t(gpsRateMs.load())*10000;
    return w<1500000?1500000:w>3500000?3500000:w;
}
static void gpsCommand(const char *body){
    if(!body||!*body)return;
    if(!strncmp(body,"PAIR864,",8)){
        const char *c=strrchr(body,',');
        long b=c?strtol(c+1,nullptr,10):0;
        if(b==4800||b==9600||b==38400||b==115200){gpsBaud.store(int(b));gpsSettingsSave();}
    }else if(!strncmp(body,"PAIR050,",8)){
        long ms=strtol(body+8,nullptr,10);
        if(ms==100||ms==200||ms==1000){gpsRateMs.store(int(ms));gpsSettingsSave();}
    }
    portENTER_CRITICAL(&gpsCmdGuard);
    snprintf(gpsCmdBuf,sizeof gpsCmdBuf,"%s",body);
    portEXIT_CRITICAL(&gpsCmdGuard);
    gpsCmdReady=true;
}
struct Gps {
    Fix fix;
    static constexpr auto port=UART_NUM_2;
    static constexpr int txPin=30,rxPin=4;
    bool owned=false;
    char line[160]{},result[96]{};
    size_t used=0;
    int64_t last=0,received=0,qualityAt=0,gnssAltitudeAt=0,gnssGoodSince=0;
    double estimate=-1,gnssAltitude{},gnssAltitudeSmooth{};
    bool gnssAltitudeGood=false;
    // GNSS 高程平滑与 20 秒质量窗口（校准门槛用）。
    bool gnssSmoothInit=false,altWinSpanInit=false,gnssStrictReady=false;
    static constexpr int64_t altWindowUs=20000000;
    int64_t altWinStart=0;
    unsigned altWinTotal=0,altWinStrict=0,altWinLegacy=0;
    double altWinMin=0,altWinMax=0;
    int baudRate=115200;
    unsigned char ggaUsed{},ggaQuality{};
    double hdop{-1};
    unsigned char sysVisible[5]{},sysUsed[5]{},pendingVisible[5]{},pendingUsed[5]{},pendingPages[5]{};
    int64_t sysAt[5]{};
    bool gsvSeen=false;
    char lastReply[72]{};
    int64_t lastValidAt=0,lastSwitchAt=0,pendingBaudAt=0,startedAt=0;
    int pendingBaud=0;
    unsigned long rawCount=0;
    bool baudFound=false;
    int rateSent=0;
    Gps(){
        if(uart_is_driver_installed(port))return;
        uart_config_t c{};
        c.baud_rate=gpsBaud.load();c.data_bits=UART_DATA_8_BITS;c.stop_bits=UART_STOP_BITS_1;
        c.parity=UART_PARITY_DISABLE;c.source_clk=UART_SCLK_DEFAULT;
        if(uart_driver_install(port,8192,512,0,nullptr,0)!=ESP_OK)return;
        if(uart_param_config(port,&c)!=ESP_OK||uart_set_pin(port,txPin,rxPin,UART_PIN_NO_CHANGE,UART_PIN_NO_CHANGE)!=ESP_OK){
            uart_driver_delete(port);return;
        }
        baudRate=c.baud_rate;
        owned=true;
    }
    ~Gps(){if(owned)uart_driver_delete(port);}
    static int systemIndex(const char *talker){
        if(!strncmp(talker,"GP",2))return 0;
        if(!strncmp(talker,"GL",2))return 1;
        if(!strncmp(talker,"GA",2))return 3;
        if(!strncmp(talker,"BD",2)||!strncmp(talker,"GB",2)||!strncmp(talker,"BM",2))return 2;
        if(!strncmp(talker,"GQ",2)||!strncmp(talker,"QZ",2))return 4;
        return -1;
    }
    void setBaud(int b){
        if(!owned)return;
        if(uart_set_baudrate(port,b)==ESP_OK){baudRate=b;uart_flush_input(port);}
    }
    void send(const char *body){
        if(!owned||!body||!*body)return;
        char buf[96];size_t n=0;
        buf[n++]='$';
        for(const char *q=body;*q&&n<sizeof(buf)-6;q++)buf[n++]=*q;
        unsigned sum=0;
        for(size_t i=1;i<n;i++)sum^=uint8_t(buf[i]);
        n+=size_t(snprintf(buf+n,sizeof(buf)-n,"*%02X",sum));
        int written=uart_write_bytes(port,buf,n);
        printf("[SENSOR] gps cmd=%s bytes=%d\n",buf,written);
        if(!strncmp(body,"PAIR864,",8)){
            const char *comma=strrchr(body,',');
            if(comma){
                char *e=nullptr;
                long nb=strtol(comma+1,&e,10);
                if(!*e&&nb>=2400&&nb<=921600){
                    pendingBaud=int(nb);
                    pendingBaudAt=esp_timer_get_time()+400000;
                    baudFound=false;
                    rateSent=0;
                }
            }
        }
    }
    void parse(){
        if(!strncmp(line,"$PAIR",5)||!strncmp(line,"$PQ",4)){
            size_t n=strlen(line);
            if(n>=sizeof lastReply)n=sizeof lastReply-1;
            memcpy(lastReply,line,n);lastReply[n]=0;
            lastValidAt=esp_timer_get_time();
            return;
        }
        char *end=strchr(line,'*');
        if(!end||end-line<7||line[0]!='$'||strlen(end+1)!=2)return;
        unsigned sum=0;
        for(auto p=line+1;p<end;p++)sum^=uint8_t(*p);
        char *tail=nullptr;
        if(strtoul(end+1,&tail,16)!=sum||*tail)return;
        *end=0;
        char *p=line;
        char *f[24]{};
        size_t fields=0;
        while(fields<sizeof(f)/sizeof(f[0])&&(f[fields]=strsep(&p,","))!=nullptr)++fields;
        if(fields<4)return;
        if(!strcmp(f[0]+3,"GSV")){
            lastValidAt=esp_timer_get_time();
            int idx=systemIndex(f[0]+1);
            if(idx<0)return;
            char *e=nullptr;
            long total=strtol(f[1],&e,10);if(*e||total<1||total>8)return;
            long page=strtol(f[2],&e,10);if(*e||page<1||page>total)return;
            long view=strtol(f[3],&e,10);if(*e||view<0||view>255)return;
            if(page==1){pendingUsed[idx]=0;pendingVisible[idx]=0;}
            pendingPages[idx]=static_cast<unsigned char>(page);
            pendingVisible[idx]=static_cast<unsigned char>(view);
            for(size_t k=4;k+3<fields;k+=4){
                if(!*f[k+3])continue;
                char *se=nullptr;
                long snr=strtol(f[k+3],&se,10);
                if(!*se&&snr>0)++pendingUsed[idx];
            }
            if(page>=total){
                sysVisible[idx]=pendingVisible[idx];
                sysUsed[idx]=pendingUsed[idx];
                sysAt[idx]=lastValidAt;
                pendingPages[idx]=0;
                gsvSeen=true;
            }
            return;
        }
        if(fields<9)return;
        if(!strcmp(f[0]+3,"GGA")){
            const auto now=esp_timer_get_time();
            lastValidAt=now;
            char *qualityEnd=nullptr,*satellitesEnd=nullptr,*hdopEnd=nullptr;
            long quality=strtol(f[6],&qualityEnd,10);
            long satellites=strtol(f[7],&satellitesEnd,10);
            double dop=strtod(f[8],&hdopEnd);
            bool qualityValid=*f[6]&&!*qualityEnd&&quality>0;
            bool hdopValid=*f[8]&&!*hdopEnd&&std::isfinite(dop)&&dop>0;
            ggaQuality=qualityValid?static_cast<unsigned char>(quality):0;
            ggaUsed=satellitesEnd&&!*satellitesEnd&&satellites>=0&&satellites<256?static_cast<unsigned char>(satellites):0;
            hdop=hdopValid?dop:-1;
            estimate=qualityValid&&hdopValid&&dop<=10?dop*5:-1;
            qualityAt=now;
            char *altitudeEnd=nullptr;
            double altitude=fields>10&&*f[9]?strtod(f[9],&altitudeEnd):0;
            bool altitudeValid=fields>10&&*f[9]&&!*altitudeEnd&&!strcmp(f[10],"M")&&
                std::isfinite(altitude)&&altitude>=-500&&altitude<=9000;
            bool satValid=satellitesEnd&&!*satellitesEnd;
            bool calibrationQuality=qualityValid&&satValid&&satellites>=6&&hdopValid&&dop<=1.5&&altitudeValid;
            bool strictQuality=qualityValid&&satValid&&satellites>=7&&hdopValid&&dop<=1.2&&altitudeValid;
            if(altWinStart&&now-altWinStart>=altWindowUs){
                // 先结算已满一个窗口的统计，再开启新窗口；原实现先清零导致 windowReady 永远为假。
                double span=altWinSpanInit?altWinMax-altWinMin:1e9;
                bool full=altWinTotal>=5&&altWinSpanInit;
                bool strictOk=full&&altWinStrict*10>=altWinTotal*9&&span<=6.0;
                bool relaxedOk=full&&altWinLegacy*10>=altWinTotal*8&&span<=10.0;
                gnssStrictReady=strictOk||relaxedOk;
                altWinStart=now;altWinTotal=0;altWinStrict=0;altWinLegacy=0;altWinSpanInit=false;
            }else if(!altWinStart)altWinStart=now;
            altWinTotal++;
            if(strictQuality)altWinStrict++;
            if(calibrationQuality){
                altWinLegacy++;
                const double tauUs=4000000.0;
                if(!gnssSmoothInit){gnssAltitudeSmooth=altitude;gnssSmoothInit=true;}
                else{
                    double dt=double(std::max<int64_t>(0,now-gnssAltitudeAt));
                    gnssAltitudeSmooth+=(1.0-std::exp(-dt/tauUs))*(altitude-gnssAltitudeSmooth);
                }
                if(!altWinSpanInit){altWinMin=altitude;altWinMax=altitude;altWinSpanInit=true;}
                else{
                    altWinMin=std::min(altWinMin,altitude);
                    altWinMax=std::max(altWinMax,altitude);
                }
                if(!gnssAltitudeGood||now-gnssAltitudeAt>gpsFreshUs())gnssGoodSince=now;
                gnssAltitude=gnssAltitudeSmooth;
                gnssAltitudeAt=now;
                gnssAltitudeGood=true;
            }else{
                gnssAltitudeGood=false;
                gnssGoodSince=0;
            }
            // 窗口结果只在满 20 秒结算时更新（见上），这里直接返回。
            return;
        }
        if(strcmp(f[0]+3,"RMC"))return;
        last=esp_timer_get_time();
        lastValidAt=last;
        fix={};
        if(last-qualityAt<gpsFreshUs())fix.accuracy=estimate;
        strcpy(result,"已通信 · 未定位");
        if(strcmp(f[2],"A")||!*f[3]||!*f[5])return;
        auto lat=strtod(f[3],&tail);
        if(*tail)return;
        auto lon=strtod(f[5],&tail);
        if(*tail||!(lat>=0&&lat<=9000&&lon>=0&&lon<=18000)||fmod(lat,100)>=60||fmod(lon,100)>=60)return;
        if((strcmp(f[4],"N")&&strcmp(f[4],"S"))||(strcmp(f[6],"E")&&strcmp(f[6],"W")))return;
        auto deg=[](double x){return int(x/100)+fmod(x,100)/60.;};
        double speed=strtod(f[7],&tail)*1.852;
        fix.lat=deg(lat)*(f[4][0]=='S'?-1:1);
        fix.lon=deg(lon)*(f[6][0]=='W'?-1:1);
        fix.stamp=last;
        if(*f[7]&&!*tail&&speed>=0&&speed<1000)fix.speed=speed;
        char *stop;
        double course=strtod(f[8],&stop);
        if(*f[8]&&!*stop&&course>=0&&course<360&&fix.speed>3)fix.course=course;
        if(*f[7]&&!*tail&&speed>=0&&speed<1000)
            snprintf(result,sizeof(result),"%s%.5f  %s%.5f  %.1f km/h",f[4],deg(lat),f[6],deg(lon),speed);
        else snprintf(result,sizeof(result),"%s%.5f  %s%.5f  -- km/h",f[4],deg(lat),f[6],deg(lon));
    }
    void sample(char *s){
        if(!owned){strcpy(s,"串口不可用");return;}
        if(gpsCmdReady.exchange(false)){
            char cmd[96];
            portENTER_CRITICAL(&gpsCmdGuard);
            snprintf(cmd,sizeof cmd,"%s",gpsCmdBuf);
            portEXIT_CRITICAL(&gpsCmdGuard);
            send(cmd);
        }
        uint8_t data[256];
        for(int i=0;i<16;i++){
            int n=uart_read_bytes(port,data,sizeof data,0);
            if(n<=0)break;
            rawCount+=(unsigned long)n;
            received=esp_timer_get_time();
            for(int j=0;j<n;j++){
                char c=data[j];
                if(c=='$'){used=1;line[0]=c;}
                else if(c=='\n'||c=='\r'){if(used){line[used]=0;parse();used=0;}}
                else if(used&&used<sizeof(line)-1)line[used++]=c;
                else used=0;
            }
        }
        auto now=esp_timer_get_time();
        if(!startedAt)startedAt=now;
        if(pendingBaud&&now>=pendingBaudAt){
            setBaud(pendingBaud);
            printf("[SENSOR] gps baud=%d\n",baudRate);
            pendingBaud=0;
            rawCount=0;
        }
        // 模块已能通信：记录实际波特率并下发保存的频率；之后不再自动轮换波特率。
        if(lastValidAt&&now-lastValidAt<2000000){
            if(!baudFound){
                baudFound=true;
                printf("[SENSOR] gps locked baud=%d\n",baudRate);
                if(baudRate!=gpsBaud.load()){gpsBaud.store(baudRate);gpsSettingsSave();}
            }
            int wantRate=gpsRateMs.load();
            if(rateSent!=wantRate){
                char cmd[32];
                snprintf(cmd,sizeof cmd,"PAIR050,%d",wantRate);
                send(cmd);
                rateSent=wantRate;
            }
        }
        // 上电后先给模块 12 秒启动时间，期间不轮换波特率，避免开机绕圈。
        if(owned&&!baudFound&&now-startedAt>12000000&&now-lastValidAt>5000000&&now-lastSwitchAt>3000000){
            static constexpr int bauds[]={115200,9600,38400,4800};
            size_t index=0;
            for(size_t i=0;i<sizeof(bauds)/sizeof(bauds[0]);i++)if(bauds[i]==baudRate){index=i;break;}
            int next=bauds[(index+1)%(sizeof(bauds)/sizeof(bauds[0]))];
            printf("[SENSOR] gps baud=%d raw=%lu\n",baudRate,rawCount);
            rawCount=0;
            setBaud(next);
            lastSwitchAt=now;
        }
        strcpy(s,last&&lastValidAt&&now-lastValidAt<gpsFreshUs()?result:received&&now-received<gpsFreshUs()?"无有效 RMC":"未收到数据");
    }
};
static void scan(){
    Gps gps;
    double p0=1013.25,basePressure=0,rateBaseAltitude=0,lastP0Candidate=0,previousBarPressure=0;
    int64_t rateBaseStamp=0,pressureSampleAt=0;
    int64_t lastP0GgaAt=0,lastP0Update=0;
    bool basePressureSet=false,p0Calibrated=false;
    bool tempHeightValid=false;
    double tempHeight=0;
    double pressureFilter[4]{};
    int pressureFilterCount=0,pressureFilterIndex=0;
    int logState=0;
    int64_t lastBarLog=0,lastGpsLog=0;
    i2c_master_bus_handle_t board=nullptr;
    i2c_master_get_bus_handle(I2C_NUM_0,&board);
    ExternalBus ext;
    ExternalDevice imu28{ext,0x28},imu29{ext,0x29},imu49{ext,0x49},sht{ext,0x44},lux{ext,0x10},ina{ext,0x40};
    const auto imuReady=esp_timer_get_time()+1000000;
    bool identified=false;
    // Only one sensor_diag task runs at a time; keep the large buffers off the stack.
    static char imuStatus[100];
    strcpy(imuStatus,"等待九轴启动");
    bool active=false;
    static Snapshot snap;
    // 慢速传感器上一轮读数，GPS 高频轮询时沿用，避免界面刷新成 --。
    static char slowHold[7][100];
    static bool convPending=false;
    static int64_t convAt=0;
    do{
        bool force=retry.exchange(false);
        if(force){detecting=true;printf("[SENSOR] manual detection start\n");}
        auto begin=esp_timer_get_time();
        static int64_t lastSlow=0;
        bool slow=force||!lastSlow||begin-lastSlow>=1000000;
        snap=Snapshot{};
        for(int i:{0,2,3,4,5,6})snprintf(snap.row[i],100,"%s",slowHold[i]);
        if(active&&!enableWire){gpio_reset_pin(wire::pin);active=false;convPending=false;}
        if(enableWire&&!active){
            gpio_set_level(wire::pin,1);
            active=gpio_set_direction(wire::pin,GPIO_MODE_INPUT_OUTPUT_OD)==ESP_OK;
        }
        static BarometerSample barometer{};
        if(slow&&active&&!convPending){convPending=wire::start();if(convPending)convAt=esp_timer_get_time();}
        if(slow){
            if(begin>=imuReady){
                bool found=false;
                for(auto dev:{&imu28,&imu29,&imu49}){
                    if(!dev->due(force))continue;
                    if(heading(*dev,snap.row[0],force||!identified)){
                        snprintf(imuStatus,sizeof imuStatus,"九轴已识别 0x%02X",unsigned(dev->addr));
                        found=true;break;
                    }
                    if(snap.row[0][0]){
                        size_t statusLength=std::min(sizeof(imuStatus)-1,strlen(snap.row[0]));
                        memcpy(imuStatus,snap.row[0],statusLength);
                        imuStatus[statusLength]=0;
                    }else if(dev->online)snprintf(imuStatus,sizeof imuStatus,"九轴 0x%02X 应答，芯片或融合未就绪",unsigned(dev->addr));
                    else if(!imu28.online&&!imu29.online&&!imu49.online)
                        strcpy(imuStatus,"九轴无有效数据 0x28/0x29/0x49");
                }
                identified=found;
            }
            barometer=BarometerSample{};
            {Device d(board,0x76);if(!d.h){Device alt(board,0x77);pressure(alt,snap.row[2],barometer);}else pressure(d,snap.row[2],barometer);}
            if(barometer.pressure>0)pressureSampleAt=esp_timer_get_time();
            if(sht.due(force))cabin(sht,snap.row[3]);
            if(lux.due(force))light(lux,snap.row[5]);
            else if(!lux.online)strcpy(snap.row[5],"VEML7700 未响应，等待重试");
            if(ina.due(force))power(ina,snap.row[6]);
            for(int i:{0,2,3,5,6})snprintf(slowHold[i],100,"%s",snap.row[i]);
        }
        if(convPending&&esp_timer_get_time()-convAt>=750000){
            wire::finish(snap.row[4]);
            snprintf(slowHold[4],100,"%s",snap.row[4]);
            convPending=false;
        }else if(!*snap.row[4])strcpy(snap.row[4],active?"未响应":"未启用 · GPIO29");
        gps.sample(snap.row[1]);
        snap.fix=cruise::selectFix(gps.fix);
        snap.stamp=esp_timer_get_time();
        snap.gps.gsvSeen=gps.gsvSeen;
        snap.gps.ggaUsed=gps.ggaUsed;
        snap.gps.ggaQuality=gps.ggaQuality;
        snap.gps.hdop=gps.hdop;
        snap.gps.baud=gps.baudRate;
        snprintf(snap.gps.lastReply,sizeof snap.gps.lastReply,"%s",gps.lastReply);
        for(int i=0;i<5;i++){
            const bool fresh=gps.sysAt[i]&&snap.stamp-gps.sysAt[i]<5000000;
            snap.gps.visible[i]=fresh?gps.sysVisible[i]:0;
            snap.gps.used[i]=fresh?gps.sysUsed[i]:0;
        }
        double previousPressure=previousBarPressure;
        Fix previousFix{};
        int64_t previousStamp=0;
        portENTER_CRITICAL(&guard);
        if(latest.stamp){
            previousFix=latest.fix;
            previousStamp=latest.stamp;
        }
        portEXIT_CRITICAL(&guard);
        if(slow&&barometer.pressure>0){
            pressureFilter[pressureFilterIndex]=barometer.pressure;
            pressureFilterIndex=(pressureFilterIndex+1)%4;
            if(pressureFilterCount<4)pressureFilterCount++;
            double pressureSum=0;
            for(int i=0;i<pressureFilterCount;i++)pressureSum+=pressureFilter[i];
            const double rawPressure=barometer.pressure;
            barometer.pressure=pressureSum/pressureFilterCount;
            previousBarPressure=barometer.pressure;
            // 温度修正：按实测气温换算海平面等效温度，替代固定 15°C 标准大气。
            const double ambient=std::isfinite(barometer.temperature)?std::clamp(barometer.temperature,-25.0,45.0):15.0;
            auto heightScale=[&](double heightEstimate){
                const double seaLevelK=std::clamp(ambient+273.15+0.0065*std::clamp(heightEstimate,-500.0,9000.0),250.0,325.0);
                return seaLevelK/0.0065;
            };
            bool goodGnss=gps.gnssAltitudeGood&&snap.stamp-gps.gnssAltitudeAt<gpsFreshUs()&&
                gps.gnssStrictReady;
            if(goodGnss&&gps.gnssAltitudeAt!=lastP0GgaAt&&
               std::llabs(gps.gnssAltitudeAt-pressureSampleAt)<=2500000){
                lastP0GgaAt=gps.gnssAltitudeAt;
                const double gnssHeight=std::clamp(gps.gnssAltitude,-500.0,9000.0);
                double pressureRatio=1.0-gnssHeight/heightScale(gnssHeight);
                double candidate=rawPressure/std::pow(pressureRatio,1.0/0.190294957);
                if(std::isfinite(candidate)&&candidate>=800&&candidate<=1100){
                    double elapsed=lastP0Update?
                        std::clamp((snap.stamp-lastP0Update)/1000000.0,0.0,10.0):1.0;
                    double alpha=(!p0Calibrated||std::fabs(candidate-p0)>0.5)?
                        1.0:1.0-std::exp(-elapsed/300.0);
                    p0+=alpha*(candidate-p0);
                    lastP0Candidate=candidate;
                    p0Calibrated=true;
                    lastP0Update=snap.stamp;
                }
            }
            barometer.referencePressure=p0;
            barometer.referenceCalibrated=p0Calibrated;
            barometer.hasGnssAltitude=gps.gnssAltitudeGood&&snap.stamp-gps.gnssAltitudeAt<gpsFreshUs();
            if(barometer.hasGnssAltitude)barometer.gnssAltitude=gps.gnssAltitude;
            auto altitudeAtPressure=[&](double pressure,double reference,double heightEstimate){
                return heightScale(heightEstimate)*(1.0-std::pow(pressure/reference,0.190294957));
            };
            double altEstimate=tempHeightValid?tempHeight:(gps.gnssAltitudeGood?gps.gnssAltitude:0.0);
            for(int i=0;i<2;i++)altEstimate=altitudeAtPressure(barometer.pressure,p0,altEstimate);
            tempHeight=altEstimate;tempHeightValid=true;
            barometer.altitude=altEstimate;
            if(!basePressureSet){basePressure=barometer.pressure;basePressureSet=true;}
            barometer.relativeAltitude=barometer.altitude-altitudeAtPressure(basePressure,p0,altEstimate);
            if(!rateBaseStamp){rateBaseAltitude=barometer.relativeAltitude;rateBaseStamp=snap.stamp;}
            auto rateElapsed=snap.stamp-rateBaseStamp;
            if(rateElapsed>0&&rateElapsed<=120000000)
                barometer.verticalSpeed=(barometer.relativeAltitude-rateBaseAltitude)*60000000.0/rateElapsed;
            if(previousPressure>0&&previousStamp&&snap.fix.stamp&&previousFix.stamp&&
               snap.stamp-previousStamp<=gpsFreshUs()&&snap.fix.accuracy>0&&snap.fix.accuracy<=25&&
               previousFix.accuracy>0&&previousFix.accuracy<=25){
                constexpr double radians=3.14159265358979323846/180.0;
                double meanLat=(snap.fix.lat+previousFix.lat)*0.5*radians;
                double dx=(snap.fix.lon-previousFix.lon)*radians*6371000.0*std::cos(meanLat);
                double dy=(snap.fix.lat-previousFix.lat)*radians*6371000.0;
                double distance=std::hypot(dx,dy);
                double minDistance=std::max(4.0,(snap.fix.accuracy+previousFix.accuracy)*0.5);
                if(distance>=minDistance&&distance<=200){
                    double previousAltitude=altitudeAtPressure(previousPressure,p0,altEstimate);
                    double grade=(barometer.altitude-previousAltitude)/distance*100.0;
                    if(std::isfinite(grade)&&std::fabs(grade)<=50){
                        barometer.grade=grade;
                        barometer.hasGrade=true;
                    }
                }
            }
            bool moving=snap.fix.stamp&&snap.fix.speed>=3;
            int64_t interval=(moving?5:60)*1000000LL;
            bool logDue=!lastBarLog||snap.stamp-lastBarLog>=interval;
            if(logDue){
                auto utc=std::time(nullptr);
                barometer.uptimeMs=snap.stamp/1000;
                barometer.utcEpoch=utc>=1700000000?int64_t(utc):0;
                logState=cruise::appendBarometer(barometer,snap.fix);
                rateBaseAltitude=barometer.relativeAltitude;
                rateBaseStamp=snap.stamp;
                lastBarLog=snap.stamp;
            }
        }
        if(!snap.row[0][0])snprintf(snap.row[0],sizeof snap.row[0],"%s",imuStatus);
        for(size_t i=0;i<7;i++){
            auto &r=snap.row[i];
            if(!*r||(i!=5&&i!=0&&i!=1&&!strchr("0123456789-NS",r[0])&&strncmp(r,"约 ",4)&&strncmp(r,"系统",6)))strcpy(r,"--");
        }
        bool gnssFresh=gps.gnssAltitudeGood&&snap.stamp-gps.gnssAltitudeAt<gpsFreshUs()&&
            snap.stamp-gps.gnssGoodSince>=10000000;
        const char *p0Status=!p0Calibrated?"待GNSS":!gnssFresh?"保持":
            std::fabs(lastP0Candidate-p0)<0.2?"已校准":"校准中";
        unsigned p0Centi=unsigned(std::lround(p0*100.0));
        char p0Line[64];
        snprintf(p0Line,sizeof(p0Line),"P0 %u.%02u hPa %s",p0Centi/100,p0Centi%100,p0Status);
        size_t readingLength=strlen(snap.row[2]),prefixLength=strlen(p0Line);
        if(prefixLength+readingLength+1<sizeof(snap.row[2])){
            memmove(snap.row[2]+prefixLength+1,snap.row[2],readingLength+1);
            memcpy(snap.row[2],p0Line,prefixLength);
            snap.row[2][prefixLength]='\n';
        }
        if(barometer.pressure>0){
            char grade[20];
            if(barometer.hasGrade)snprintf(grade,sizeof grade,"%.0f%%",barometer.grade);
            else strcpy(grade,"等GPS");
            const char *logText=logState==1?"已写":logState==2?"忙":logState==3?"不可用":
                logState==4?"文件失败":logState==5?"写失败":logState==6?"模拟器":"待记录";
            snprintf(snap.detail,sizeof snap.detail,
                "海拔%.0fm Δh%+.0fm 垂速%+.0fm/min 坡度%s TF%s\nP0修天气压；Δh判升降",
                barometer.altitude,barometer.relativeAltitude,barometer.verticalSpeed,grade,logText);
            snap.hasAltitude=true;snap.altitude=barometer.altitude;
            snap.altitudeCalibrated=p0Calibrated;
        }else snprintf(snap.detail,sizeof snap.detail,
            "BMP无数据 TF暂停\nP0待校；Δh判升降");
        // 定位数据诊断日志：每秒一行，用于在真机日志中核对坐标、海拔与串口状态。
        if(!lastGpsLog||snap.stamp-lastGpsLog>=1000000){
            lastGpsLog=snap.stamp;
            if(snap.fix.stamp)
                printf("[P4-GPS] lat=%.7f lon=%.7f spd=%.1f crs=%.0f acc=%.1f age=%lldms sat=%u hdop=%.1f q=%u baud=%d alt=%.1f cal=%d galt=%.1f gok=%d win=%d span=%.1f dt=%lldms p0=%.2f bar=%.2f\n",
                    snap.fix.lat,snap.fix.lon,snap.fix.speed,snap.fix.course,snap.fix.accuracy,
                    (long long)((snap.stamp-snap.fix.stamp)/1000),
                    unsigned(gps.ggaUsed),gps.hdop,unsigned(gps.ggaQuality),gps.baudRate,
                    snap.altitude,snap.altitudeCalibrated?1:0,
                    gps.gnssAltitude,gps.gnssAltitudeGood?1:0,gps.gnssStrictReady?1:0,
                    gps.altWinSpanInit?gps.altWinMax-gps.altWinMin:0.0,
                    (long long)(gps.gnssAltitudeAt-pressureSampleAt)/1000,p0,barometer.pressure);
            else
                printf("[P4-GPS] lat=-- lon=-- age=-1 sat=%u hdop=%.1f q=%u baud=%d alt=%.1f cal=%d galt=%.1f gok=%d win=%d span=%.1f dt=%lldms p0=%.2f bar=%.2f\n",
                    unsigned(gps.ggaUsed),gps.hdop,unsigned(gps.ggaQuality),gps.baudRate,
                    snap.altitude,snap.altitudeCalibrated?1:0,
                    gps.gnssAltitude,gps.gnssAltitudeGood?1:0,gps.gnssStrictReady?1:0,
                    gps.altWinSpanInit?gps.altWinMax-gps.altWinMin:0.0,
                    (long long)(gps.gnssAltitudeAt-pressureSampleAt)/1000,p0,barometer.pressure);
        }
        portENTER_CRITICAL(&guard);latest=snap;portEXIT_CRITICAL(&guard);
        ++rounds;detecting=false;
        if(force)printf("[SENSOR] manual detection complete round=%u\n",rounds.load());
        if(slow)lastSlow=begin;
        // 轮询间隔跟随 GPS 频率：10Hz 100ms、5Hz 200ms、1Hz 1000ms。
        int64_t period=std::max<int64_t>(100000,gpsRateMs.load()*1000LL);
        while(wanted&&!retry&&esp_timer_get_time()-begin<period)waitMs(20);
    }while(wanted);
    if(active)gpio_reset_pin(wire::pin);
}
static void start(){
    static bool gpsLoaded;
    if(!gpsLoaded){gpsLoaded=true;gpsSettingsLoad();}
    wanted=true;
    if(running.exchange(true))return;
    if(xTaskCreate([](void*){scan();running=false;vTaskDelete(nullptr);},"sensor_diag",12288,nullptr,3,nullptr)!=pdPASS)running=false;
}
}
