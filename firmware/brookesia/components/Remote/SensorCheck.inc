#include "driver/i2c_master.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "esp_rom_sys.h"
#include <cmath>
#include <cstdlib>

namespace diagnostics {
struct Fix { double lat{},lon{},speed{-1},course{-1},accuracy{-1}; int64_t stamp{}; };
struct Snapshot { char row[7][100]; Fix fix; int64_t stamp{}; };
static std::atomic<bool> tracking{};
static Snapshot latest{};
static portMUX_TYPE guard=portMUX_INITIALIZER_UNLOCKED;
static std::atomic<bool> wanted{}, running{}, retry{}, enableWire{}, calibrating{};
static void waitMs(unsigned ms){vTaskDelay(pdMS_TO_TICKS(ms)+1);}
static int le(const uint8_t *p){return p[0]+256*p[1];}
static int be(const uint8_t *p){return p[1]+256*p[0];}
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
static void heading(Device &d,char *s){
    uint8_t id,mode,b[6],cal,sys;
    if(!d.ready(s)||!d.read(0,&id,1))return;
    if(id!=0xa0){strcpy(s,"型号不符");return;}
    if(!d.read(0x3d,&mode,1))return;
    if(mode!=12){
        if(!d.set(0x3d,0))return;
        waitMs(25);
        if(!d.set(0x3d,12))return;
        waitMs(30);
    }
    if(!d.read(0x35,&cal,1)||!d.read(0x39,&sys,1)||!d.read(0x1a,b,6))return;
    if(sys!=5){strcpy(s,"融合未就绪");return;}
    if(calibrating){
        snprintf(s,100,"系统%d 陀螺%d 加速%d 磁%d",cal>>6,(cal>>4)&3,(cal>>2)&3,cal&3);
    }else{
        snprintf(s,100,"%.1f°  横滚%.0f°  俯仰%.0f° %s",le(b)/16.,int16_t(le(b+2))/16.,int16_t(le(b+4))/16.,cal==255?"":"待校准");
    }
}
static void pressure(Device &d,char *s){
    uint8_t id,c[21],b[6],status;
    if(!d.ready(s)||!d.read(0,&id,1))return;
    if(id!=0x60&&id!=0x50){strcpy(s,"型号不符");return;}
    if(!d.read(0x31,c,21)||!d.set(0x1b,0x13))return;
    waitMs(50);
    if(!d.read(3,&status,1)||(status&0x60)!=0x60||!d.read(4,b,6))return;
    auto signed16=[&](int i){return int16_t(le(c+i));};
    auto signed8=[&](int i){return int8_t(c[i]);};
    double x=le(b)+65536.*b[2],delta=le(b+3)+65536.*b[5]-256.*le(c);
    double t=delta*(le(c+2)*0x1p-30+delta*signed8(4)*0x1p-48);
    double offset=8.*le(c+11)+t*(le(c+13)*0x1p-6+t*(signed8(15)*0x1p-8+t*signed8(16)*0x1p-15));
    double gain=(signed16(5)-16384)*0x1p-20+t*((signed16(7)-16384)*0x1p-29+t*(signed8(9)*0x1p-32+t*signed8(10)*0x1p-37));
    double p=(offset+x*(gain+x*((signed16(17)+t*signed8(19))*0x1p-48+x*signed8(20)*0x1p-65)))/100.;
    if(p>=300&&p<=1250)snprintf(s,100,"%.2f hPa",p);
}
static void cabin(Device &d,char *s){
    uint8_t cmd=0xfd,b[6];
    if(!d.ready(s)||i2c_master_transmit(d.h,&cmd,1,40)!=ESP_OK)return;
    waitMs(12);
    if(i2c_master_receive(d.h,b,6,40)!=ESP_OK)return;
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
static void light(Device &d,char *s){
    uint8_t b[2],cfg[]={0,0,0x18};
    if(!d.ready(s)||!d.read(0,b,2))return;
    if(le(b)!=0x1800){
        if(i2c_master_transmit(d.h,cfg,3,40)!=ESP_OK)return;
        waitMs(200);
        if(!d.read(0,b,2)||le(b)!=0x1800)return;
    }
    if(d.read(4,b,2)){
        if(le(b)==65535)strcpy(s,"超量程");
        else snprintf(s,100,"约 %.1f lx",le(b)*0.4608);
    }
}
static void power(Device &d,char *s){
    uint8_t b[2],v[2];
    if(!d.ready(s)||!d.read(0xfe,b,2)||be(b)!=0x5449||!d.read(0xff,b,2)||(be(b)>>4)!=0x226)return;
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
struct Gps {
    Fix fix;
    static constexpr auto port=UART_NUM_2;
    bool owned=false;
    char line[120]{},result[96]{};
    size_t used=0;
    int64_t last=0,received=0,qualityAt=0;
    double estimate=-1;
    Gps(){
        if(uart_is_driver_installed(port))return;
        uart_config_t c{};
        c.baud_rate=9600;c.data_bits=UART_DATA_8_BITS;c.stop_bits=UART_STOP_BITS_1;
        c.parity=UART_PARITY_DISABLE;c.source_clk=UART_SCLK_DEFAULT;
        if(uart_driver_install(port,4096,0,0,nullptr,0)!=ESP_OK)return;
        if(uart_param_config(port,&c)!=ESP_OK||uart_set_pin(port,UART_PIN_NO_CHANGE,28,UART_PIN_NO_CHANGE,UART_PIN_NO_CHANGE)!=ESP_OK){
            uart_driver_delete(port);return;
        }
        owned=true;
    }
    ~Gps(){if(owned)uart_driver_delete(port);}
    void parse(){
        char *end=strchr(line,'*');
        if(!end||end-line<7||(strncmp(line+3,"RMC,",4)&&strncmp(line+3,"GGA,",4))||strlen(end+1)!=2)return;
        unsigned sum=0;
        for(auto p=line+1;p<end;p++)sum^=uint8_t(*p);
        char *tail=nullptr;
        if(strtoul(end+1,&tail,16)!=sum||*tail)return;
        *end=0;
        char *p=line;
        char *f[9];
        for(auto &v:f){v=strsep(&p,",");if(!v)return;}
        if(!strcmp(f[0]+3,"GGA")){
            double hdop=strtod(f[8],&tail);
            estimate=atoi(f[6])>0&&!*tail&&hdop>0&&hdop<=10?hdop*5:-1;
            qualityAt=esp_timer_get_time();
            return;
        }
        last=esp_timer_get_time();
        fix={};
        if(last-qualityAt<3500000)fix.accuracy=estimate;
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
        uint8_t data[256];
        for(int i=0;i<16;i++){
            int n=uart_read_bytes(port,data,sizeof data,0);
            if(n<=0)break;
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
        strcpy(s,last&&now-last<3500000?result:received&&now-received<3500000?"无有效 RMC":"未收到数据");
    }
};
static void scan(){
    Gps gps;
    i2c_master_bus_handle_t board=nullptr,ext=nullptr;
    i2c_master_get_bus_handle(I2C_NUM_0,&board);
    i2c_master_bus_config_t cfg{};
    cfg.i2c_port=I2C_NUM_1;cfg.sda_io_num=GPIO_NUM_47;cfg.scl_io_num=GPIO_NUM_46;
    cfg.clk_source=I2C_CLK_SRC_DEFAULT;cfg.glitch_ignore_cnt=7;cfg.flags.enable_internal_pullup=true;
    if(i2c_new_master_bus(&cfg,&ext)!=ESP_OK)ext=nullptr;
    bool active=false;
    do{
        retry=false;
        Snapshot snap{};
        if(active&&!enableWire){gpio_reset_pin(wire::pin);active=false;}
        if(enableWire&&!active){
            gpio_set_level(wire::pin,1);
            active=gpio_set_direction(wire::pin,GPIO_MODE_INPUT_OUTPUT_OD)==ESP_OK;
        }
        bool converting=active&&wire::start();
        auto begin=esp_timer_get_time();
        {Device d(ext,0x28);if(!d.h){Device alt(ext,0x29);heading(alt,snap.row[0]);}else heading(d,snap.row[0]);}
        {Device d(board,0x76);if(!d.h){Device alt(board,0x77);pressure(alt,snap.row[2]);}else pressure(d,snap.row[2]);}
        {Device d(ext,0x44);cabin(d,snap.row[3]);}
        {Device d(ext,0x10);light(d,snap.row[5]);}
        {Device d(ext,0x40);power(d,snap.row[6]);}
        while(wanted&&converting&&esp_timer_get_time()-begin<760000)waitMs(25);
        if(!wanted)break;
        if(converting)wire::finish(snap.row[4]);
        else strcpy(snap.row[4],active?"未响应":"未启用 · GPIO29");
        gps.sample(snap.row[1]);
        snap.fix=gps.fix;
        snap.stamp=esp_timer_get_time();
        for(auto &r:snap.row)
            if(!*r||(!strchr("0123456789-NS",r[0])&&strncmp(r,"约 ",4)&&strncmp(r,"系统",6)))strcpy(r,"--");
        portENTER_CRITICAL(&guard);latest=snap;portEXIT_CRITICAL(&guard);
        while(wanted&&!retry&&esp_timer_get_time()-begin<1000000)waitMs(50);
    }while(wanted);
    if(active)gpio_reset_pin(wire::pin);
    if(ext)i2c_del_master_bus(ext);
}
static void start(){
    wanted=true;
    if(running.exchange(true))return;
    if(xTaskCreate([](void*){scan();running=false;vTaskDelete(nullptr);},"sensor_diag",6144,nullptr,3,nullptr)!=pdPASS)running=false;
}
}
