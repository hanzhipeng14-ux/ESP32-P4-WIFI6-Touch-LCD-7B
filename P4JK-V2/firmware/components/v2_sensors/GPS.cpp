#include "GPS.hpp"
#include <cmath>
#include <cstring>
#include <cstdlib>

namespace v2::sensors {
namespace {
int hex(char c)
{
    if (c>='0' && c<='9') return c-'0';
    if (c>='a' && c<='f') return c-'a'+10;
    if (c>='A' && c<='F') return c-'A'+10;
    return -1;
}
double number(const char *s)
{
    char *end;
    const double value=std::strtod(s,&end);
    return end!=s && !*end && std::isfinite(value) ? value : NAN;
}
int integer(const char *s)
{
    const double v=number(s);
    return v>=0 && v<=255 && int(v)==v ? int(v) : -1;
}
bool coord(const char *s,const char *dir,bool lat,int32_t &out)
{
    const double raw=number(s);
    if (!(raw>=0 && raw<18100) || !dir[0] || dir[1]) return false;
    const int deg=int(raw/100);
    const double minutes=raw-100*deg, value=deg+minutes/60;
    if (minutes>=60 || value>(lat?90:180)) return false;
    const bool neg=*dir==(lat?'S':'W');
    if (!neg && *dir!=(lat?'N':'E')) return false;
    out=int32_t(std::round(value*(neg?-1e7:1e7)));
    return true;
}
bool digits(const char *s) { return std::strspn(s,"0123456789")==6; }
// UTC ddmmyy + hhmmss[.fraction]. Do not let libc normalize invalid dates.
constexpr int pair(const char *s) { return (s[0]-'0')*10+s[1]-'0'; }
constexpr int64_t epoch(const char *date,const char *time)
{
    const int day=pair(date), month=pair(date+2), year=2000+pair(date+4);
    const int h=pair(time), m=pair(time+2), s=pair(time+4);
    if (year<2024 || month<1 || month>12 || day<1 || h>23 || m>59 || s>59) return 0;
    constexpr int days[]={31,28,31,30,31,30,31,31,30,31,30,31};
    const bool leap=year%4==0; // 2024..2099
    if (day>days[month-1]+(leap && month==2)) return 0;
    int total=10957+365*(year-2000)+(year-1997)/4+day-1;
    for (int i=1;i<month;++i) total+=days[i-1]+(leap && i==2);
    int sub=0;
    if (time[6]) {
        if (time[6]!='.' || !time[7]) return 0;
        int weight=100000;
        for (auto p=time+7;*p;++p) {
            if (*p<'0' || *p>'9') return 0;
            sub+=(*p-'0')*weight;
            weight/=10;
        }
    }
    return (total*86400LL+h*3600+m*60+s)*1000000+sub;
}
static_assert(epoch("010124","000000")==1704067200000000LL);
static_assert(epoch("290224","000000.123")==1709164800123000LL);
static_assert(epoch("311224","160000")+8LL*3600000000==epoch("010125","000000"));
static_assert(epoch("290225","120000")==0 && epoch("310426","000000")==0);
static_assert(epoch("010126","240000")==0 && epoch("010126","235960")==0);
}

bool GPS::feed(char c,int64_t ms)
{
    if (c=='$') { n=1; line[0]=c; return false; }
    if (!n || c=='\r') return false;
    if (c=='\n') {
        line[n]=0;
        n=0;
        return parse(ms);
    }
    if (n>=sizeof(line)-1 || c<32 || c>126) { n=0; ++rejected; return false; }
    line[n++]=c;
    return false;
}

void GPS::expire(int64_t ms)
{
    if (fix.gga_ms && ms-fix.gga_ms>=3000) {
        fix.gga_ms=0;
        valid&=~(Altitude|Satellites);
    }
    if (fix.rmc_ms && ms-fix.rmc_ms>=3000) {
        fix.rmc_ms=0;
        valid&=~(Speed|Course);
        fix.date[0]=0;
    }
    if (!fix.gga_ms && !fix.rmc_ms) {
        valid=0;
        fix.fixed=false;
        fix.utc[0]=0;
    }
    if (ms-fix.gsa_ms>=5000) fix.gsa_ms=0;
    if (ms-fix.gsv_ms>=5000) { fix.gsv_ms=0; fix.points=0; }
}

bool GPS::parse(int64_t ms)
{
    char *star=std::strchr(line,'*');
    unsigned sum=0;
    if (star) for (char *p=line+1;p<star;++p) sum^=unsigned(*p);
    if (!star || star-line<6 || std::strlen(star)!=3 ||
        hex(star[1])!=int(sum>>4) || hex(star[2])!=int(sum&15)) {
        ++rejected;
        return false;
    }
    *star=0;
    char *f[24]={line+1};
    unsigned count=1;
    for (char *p=line+1;*p && count<24;++p) {
        if (*p==',') { *p=0; f[count++]=p+1; }
    }
    if (std::strlen(f[0])!=5 || f[0][0]!='G') return false;
    ++frames;
    const char *type=f[0]+2;
    if (!std::strcmp(type,"GSA") && count>=18) {
        fix.dimension=integer(f[2]);
        fix.pdop=number(f[15]); fix.vdop=number(f[17]);
        fix.gsa_ms=ms;
        return false;
    }
    if (!std::strcmp(type,"GSV") && count>=4 && f[0][1]=='P') {
        if (integer(f[2])==1) fix.points=0;
        fix.visible=integer(f[3]); fix.gsv_ms=ms;
        for (unsigned i=4;i+3<count && fix.points<24;i+=4) {
            int id=integer(f[i]), el=integer(f[i+1]), signal=integer(f[i+3]);
            const double az=number(f[i+2]);
            if (id<=0 || el<0 || el>90 || !(az>=0 && az<360)) continue;
            fix.sky[fix.points++]={uint16_t(az),uint8_t(el),uint8_t(signal<0?0:signal),uint8_t(id)};
        }
        return false;
    }
    const bool gga=!std::strcmp(type,"GGA");
    if (gga ? count<12 : (std::strcmp(type,"RMC") || count<10)) return false;
    expire(ms);
    fix.utc[0]=0;
    if (digits(f[1]) && (f[1][0]<'2' || (f[1][0]=='2' && f[1][1]<'4')) &&
        f[1][2]<'6' && f[1][4]<'6') {
        const char *t=f[1];
        const char utc[]={t[0],t[1],':',t[2],t[3],':',t[4],t[5],0};
        std::memcpy(fix.utc,utc,sizeof(utc));
    }
    if (gga) {
        fix.gga_ms=ms;
        fix.quality=integer(f[6]);
        fix.hdop=number(f[8]); fix.geoid=number(f[11]);
        valid&=~(Altitude|Satellites);
        const int used=integer(f[7]);
        if (used>=0) { values.satellites=used; valid|=Satellites; }
        values.altitude_m=number(f[9]);
        if (std::isfinite(values.altitude_m) && !std::strcmp(f[10],"M")) valid|=Altitude;
    } else {
        fix.rmc_ms=ms;
        rmc_utc_us=0;
        fix.date[0]=0;
        if (digits(f[9]) && !f[9][6]) {
            const char *d=f[9];
            const char date[]={'2','0',d[4],d[5],'-',d[2],d[3],'-',d[0],d[1],0};
            std::memcpy(fix.date,date,sizeof(date));
        }
        valid&=~(Speed|Course);
        values.speed_mps=number(f[7])*0.514444444;
        values.course_deg=number(f[8]);
        if (std::isfinite(values.speed_mps) && values.speed_mps>=0) valid|=Speed;
        if (values.course_deg>=0 && values.course_deg<=360) valid|=Course;
    }
    const int i=gga?2:3;
    fix.fixed=(gga ? fix.quality>0 && fix.quality<=5 : !std::strcmp(f[2],"A")) &&
        coord(f[i],f[i+1],true,values.latitude_e7) && coord(f[i+2],f[i+3],false,values.longitude_e7);
    if (!gga && fix.fixed && fix.utc[0] && fix.date[0] &&
        (count<=12 || (f[12][0]!='N' && f[12][0]!='S' && f[12][0]!='M')))
        rmc_utc_us=epoch(f[9],f[1]);
    if (fix.fixed) valid|=Latitude|Longitude;
    else valid&=Satellites;
    return true;
}
}
