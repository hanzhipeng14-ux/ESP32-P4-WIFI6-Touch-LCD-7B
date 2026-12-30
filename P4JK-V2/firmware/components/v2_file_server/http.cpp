#include "internal.hpp"
#include "v2_trace.hpp"
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cerrno>
#include <cctype>
#include <initializer_list>
#ifdef P4_SIM
#include <filesystem>
#include <windows.h>
#define strcasecmp _stricmp
#define strncasecmp _strnicmp
#else
#include "sdkconfig.h"
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <strings.h>
#endif

namespace v2::files {
namespace {
const char page[] =
#include "page.inc"
;
constexpr size_t max_path=1023;
#ifdef P4_SIM
namespace fs=std::filesystem;
fs::path root;
fs::path local(const char *path) { return root/fs::u8path(path); }
bool safe(const char *path)
{
    auto p=root;
    for (const auto &part:fs::u8path(path)) {
        p/=part;
        const auto a=GetFileAttributesW(p.c_str());
        if (a!=INVALID_FILE_ATTRIBUTES && (a&FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    }
    return true;
}
int kind(const char *p,uint64_t *bytes=nullptr)
{
    auto f=local(p);
    if (!fs::exists(f)) return 0;
    if (fs::is_directory(f)) return 2;
    if (!fs::is_regular_file(f) || fs::hard_link_count(f)>1) return -1;
    if (bytes) *bytes=fs::file_size(f);
    return 1;
}
bool move(const char *p,const char *q) { return MoveFileW(local(p).c_str(),local(q).c_str())!=0; }
bool erase(const char *p,bool dir=false) { return dir ? RemoveDirectoryW(local(p).c_str()) : DeleteFileW(local(p).c_str()); }
bool folder(const char *p) { return CreateDirectoryW(local(p).c_str(),nullptr)!=0; }
FILE *file(const char *p,bool write) { return _wfopen(local(p).c_str(),write ? L"wbx" : L"rb"); }
#else
constexpr const char *base=CONFIG_BSP_SD_MOUNT_POINT "/";
bool safe(const char *) { return true; } // FAT has no symbolic links.
int kind(const char *p,uint64_t *bytes=nullptr)
{
    struct stat st{};
    if (stat(p,&st)!=0) return errno==ENOENT ? 0 : -1;
    if (S_ISDIR(st.st_mode)) return 2;
    if (!S_ISREG(st.st_mode) || st.st_size<0) return -1;
    if (bytes) *bytes=uint64_t(st.st_size);
    return 1;
}
bool move(const char *p,const char *q) { return rename(p,q)==0; }
bool erase(const char *p,bool dir=false) { return (dir ? rmdir(p) : unlink(p))==0; }
bool folder(const char *p) { return mkdir(p,0755)==0; }
FILE *file(const char *p,bool write)
{
    if (!write) return fopen(p,"rb");
    const int fd=open(p,O_CREAT|O_WRONLY|O_EXCL,0600);
    if (fd<0) return nullptr;
    FILE *f=fdopen(fd,"wb");
    if (!f) { close(fd); unlink(p); }
    return f;
}
#endif

bool segment(const char *p)
{
    const size_t n=strlen(p);
    if (!n || n>255 || p[n-1]=='.' || p[n-1]==' ' || !strncasecmp(p,".p4-",4) ||
        strpbrk(p,"/\\:*?\"<>|")) return false;
    // Reject DOS devices even with extensions.
    const size_t stem=strcspn(p,".");
    if ((stem==3 && (!strncasecmp(p,"con",3) || !strncasecmp(p,"prn",3) ||
        !strncasecmp(p,"aux",3) || !strncasecmp(p,"nul",3))) ||
        (stem==4 && (!strncasecmp(p,"com",3) || !strncasecmp(p,"lpt",3)) && isdigit((unsigned char)p[3]))) return false;
    for (auto *u=(const unsigned char*)p; *u;) {
        unsigned c=*u++;
        if (c<32 || c==127) return false;
        if (c<128) continue;
        if (c<0xc2 || c>0xf4) return false;
        if ((c==0xe0 && *u<0xa0) || (c==0xed && *u>=0xa0) ||
            (c==0xf0 && *u<0x90) || (c==0xf4 && *u>=0x90)) return false;
        for (int k=c<0xe0 ? 1 : c<0xf0 ? 2 : 3;k;--k)
            if ((*u++ & 0xc0)!=0x80) return false;
    }
    return true;
}
int hex(char c)
{
    if (c>='0' && c<='9') return c-'0';
    if (c>='a' && c<='f') return c-'a'+10;
    if (c>='A' && c<='F') return c-'A'+10;
    return -1;
}
bool resolve(const char *raw,char *out,bool allow_root=false)
{
    char *p=out;
#ifndef P4_SIM
    strcpy(p,base);
    p+=strlen(base);
#endif
    if (!*raw) { *p=0; return allow_root; }
    auto *start=p;
    while (*raw) {
        char c=*raw++;
        if (c=='%') {
            if (hex(raw[0])<0 || hex(raw[1])<0) return false;
            c=char(hex(raw[0])*16+hex(raw[1]));
            raw+=2;
        }
        if (!c || size_t(p-out)>=max_path) return false;
        if (c=='/') {
            *p=0;
            if (!segment(start)) return false;
            start=p+1;
        }
        *p++=c;
    }
    *p=0;
    return segment(start) && safe(out);
}

bool send_all(Session &s,const char *p,size_t n)
{
    while (n && running()) {
        const int count=send(s.fd,p,int(n),0);
        if (count<=0) return false;
        n-=count;
        p+=count;
    }
    return n==0;
}
bool headers(Session &s,int code,const char *mime,long long len,const char *extra="")
{
    char size[64]{};
    if (len>=0) snprintf(size,sizeof(size),"Content-Length: %lld\r\n",len);
    const int n=snprintf(s.row,sizeof(s.row),
        "HTTP/1.1 %d %s\r\nConnection: close\r\nCache-Control: no-store\r\n"
        "X-Content-Type-Options: nosniff\r\nX-Frame-Options: DENY\r\n"
        "Content-Security-Policy: default-src 'none'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; connect-src 'self'; frame-ancestors 'none'; base-uri 'none'\r\n"
        "Content-Type: %s\r\n%s%s\r\n",code,code==200 ? "OK" : "Error",mime,size,extra);
    return n>0 && size_t(n)<sizeof(s.row) && send_all(s,s.row,n);
}
bool reply(Session &s,int code,const char *text)
{
    const size_t n=strlen(text);
    return headers(s,code,"text/plain; charset=utf-8",n) && send_all(s,text,n) && code==200;
}

bool list(Session &s)
{
    if (kind(s.path)!=2) return reply(s,404,"目录不存在");
    if (!headers(s,200,"text/plain; charset=utf-8",-1)) return false;
    auto emit=[&](const char *name,bool dir,uint64_t bytes) {
        if (!strncmp(name,".",1) && (!strcmp(name,".") || !strcmp(name,"..") || !strncasecmp(name,".p4-",4))) return true;
        if (!segment(name)) return send_all(s,"!\n",2);
        int n=snprintf(s.row,sizeof(s.row),"%c\t%llu\t%s\n",dir?'d':'f',(unsigned long long)bytes,name);
        return n>0 && size_t(n)<sizeof(s.row) && send_all(s,s.row,n);
    };
#ifdef P4_SIM
    for (const auto &entry:fs::directory_iterator(local(s.path))) {
        if ((GetFileAttributesW(entry.path().c_str())&FILE_ATTRIBUTE_REPARSE_POINT)!=0) continue;
        bool dir=entry.is_directory();
        if (!emit(entry.path().filename().u8string().c_str(),dir,dir ? 0 : entry.file_size())) return false;
    }
#else
    DIR *d=opendir(s.path);
    if (!d) return false;
    bool ok=true;
    for (;;) {
        errno=0;
        auto *entry=readdir(d);
        if (!entry) { ok=errno==0; break; }
        if (!strcmp(entry->d_name,".") || !strcmp(entry->d_name,"..")) continue;
        int n=snprintf(s.other,sizeof(s.other),"%s%s%s",s.path,s.path[strlen(s.path)-1]=='/'?"":"/",entry->d_name);
        uint64_t bytes=0;
        int type=n>0 && size_t(n)<sizeof(s.other) ? kind(s.other,&bytes) : -1;
        if (type<=0 || !emit(entry->d_name,type==2,bytes)) { ok=false; break; }
    }
    closedir(d);
    if (!ok) return false;
#endif
    return send_all(s,".\n",2);
}

bool download(Session &s)
{
    uint64_t size=0;
    FILE *f=kind(s.path,&size)==1 ? file(s.path,false) : nullptr;
    if (!f) return reply(s,404,"无法打开文件");
    bool ok=headers(s,200,"application/octet-stream",size,"Content-Disposition: attachment\r\n");
    uint64_t done=0;
    progress(Phase::Download,done,size);
    while (ok && done<size) {
        const auto n=fread(s.chunk,1,sizeof(s.chunk),f);
        ok=n && send_all(s,s.chunk,n);
        done+=n;
        progress(Phase::Download,done,size);
    }
    fclose(f);
    return ok && done==size;
}

bool upload(Session &s,uint64_t size,const char *body,size_t have,bool replace)
{
    int type=kind(s.path);
    if (type==1 && !replace) return reply(s,409,"同名文件已存在");
    if (type==0 && replace) return reply(s,409,"原文件已改变，请刷新");
    if (type<0 || type==2) return reply(s,400,"目标不可写");
    if (size>0xffffffffULL || have>size) return reply(s,413,"文件超出 FAT 单文件上限");
    const auto *slash=strrchr(s.path,'/');
    const int prefix=slash ? int(slash-s.path+1) : 0;
    snprintf(s.temp,sizeof(s.temp),"%.*s.p4-upload.tmp",prefix,s.path);
    snprintf(s.backup,sizeof(s.backup),"%.*s.p4-backup.tmp",prefix,s.path);
    if (kind(s.temp)!=0 || kind(s.backup)!=0) return reply(s,423,"目录存在待恢复的临时文件，请检查存储卡");
    FILE *f=file(s.temp,true);
    if (!f) return reply(s,507,"无法创建临时文件");
    uint64_t done=0;
    progress(Phase::Upload,0,size);
    bool ok=true;
    while (ok && done<size && running()) {
        if (!have) {
            const int n=recv(s.fd,s.chunk,int(size-done<sizeof(s.chunk)?size-done:sizeof(s.chunk)),0);
            if (n<=0) { ok=false; break; }
            body=s.chunk;
            have=size_t(n);
        }
        ok=fwrite(body,1,have,f)==have;
        done+=have;
        have=0;
        progress(Phase::Upload,done,size);
    }
    if (fclose(f)!=0) ok=false;
    if (!ok || done!=size || !running() || (replace && !move(s.path,s.backup))) {
        const bool clean=erase(s.temp);
        return reply(s,507,clean ? "传输中断或空间不足，未替换原文件" : "写入失败，临时文件清理失败");
    }
    if (!move(s.temp,s.path)) {
        const bool restored=!replace || move(s.backup,s.path);
        const bool clean=erase(s.temp);
        return reply(s,500,restored && clean ? "保存失败，原文件保留" : "恢复失败，请检查 .p4-backup.tmp 和 .p4-upload.tmp");
    }
    s.changed=true;
    if (replace && !erase(s.backup)) return reply(s,500,"文件已更新，旧备份未清除");
    return reply(s,200,"已保存");
}

bool dispatch(Session &s,trace::Operation &op)
{
    size_t used=0;
    char *end=nullptr;
    while (used<sizeof(s.header)-1 && running()) {
        const auto n=recv(s.fd,s.header+used,int(sizeof(s.header)-1-used),0);
        if (n<=0) return false;
        used+=n;
        s.header[used]=0;
        end=strstr(s.header,"\r\n\r\n");
        if (end) break;
    }
    if (!end) return reply(s,431,"请求头过长");
    const char *body=end+4;
    size_t have=used-size_t(body-s.header);
    char *first=strstr(s.header,"\r\n");
    *first=0;
    char *url=strchr(s.header,' ');
    if (!url) return reply(s,400,"请求无效");
    *url++=0;
    char *version=strchr(url,' ');
    if (!version) return reply(s,400,"请求无效");
    *version=0;
    bool host=false,token=false,length=false,origin=false;
    uint64_t size=0;
    for (char *h=first+2;h<end;) {
        char *next=strstr(h,"\r\n");
        if (!next) return false;
        *next=0;
        char *value=strchr(h,':');
        if (!value) return false;
        *value++=0;
        while (*value==' ' || *value=='\t') ++value;
        if (!strcasecmp(h,"Host")) {
            if (host || strcmp(value,s.host)) return reply(s,403,"地址不匹配");
            host=true;
        } else if (!strcasecmp(h,"Origin")) {
            if (strncmp(value,"http://",7) || strcmp(value+7,s.host)) return reply(s,403,"来源不匹配");
            origin=true;
        } else if (!strcasecmp(h,"X-TF-Request")) token=!strcmp(value,"1");
        else if (!strcasecmp(h,"Transfer-Encoding")) return reply(s,400,"请提供文件大小");
        else if (!strcasecmp(h,"Content-Length")) {
            if (length || !*value || strspn(value,"0123456789")!=strlen(value)) return reply(s,400,"长度无效");
            length=true;
            size=strtoull(value,nullptr,10);
        }
        h=next+2;
    }
    if (!host) return reply(s,403,"缺少主机地址");
    const bool get=!strcmp(s.header,"GET");
    if (get && (!strcmp(url,"/tf") || !strcmp(url,"/tf/") || !strcmp(url,"/")))
        return headers(s,200,"text/html; charset=utf-8",sizeof(page)-1) && send_all(s,page,sizeof(page)-1);
    if (!strncmp(url,"/favicon.ico",12)) return reply(s,404,"");
    if (!get && (strcmp(s.header,"POST") || !origin || !token || !length))
        return reply(s,403,"请从本机文件页操作");
    char *path=strchr(url,'?');
    if (path) *path++=0;
    else if (!strcmp(url,"/tf/list")) path=url+strlen(url);
    else return reply(s,404,"路径不存在");
    char *to=strchr(path,'&');
    if (to) *to++=0;
    for (const char *entry: {"list","get","upload","replace","delete","mkdir","rename","exists"})
        if (!strncmp(url,"/tf/",4) && !strcmp(url+4,entry)) op.tag.name=entry;
    const bool listing=get && !strcmp(url,"/tf/list");
    if (!resolve(path,s.path,listing)) return reply(s,400,"文件名或路径无效，名称限 255 字节");
#ifndef P4_SIM
    // The configuration directory also contains upload temp/backup names.
    const char *relative=s.path+strlen(base);
    if (!strncasecmp(relative,"config",6) && (!relative[6] || relative[6]=='/') &&
        (!strcmp(url,"/tf/get") || !strcmp(url,"/tf/rename")))
        return reply(s,403,"配置目录禁止下载和改名");
#endif
    if (get && token && !strcmp(url,"/tf/exists"))
        return reply(s,200,kind(s.path)==0 ? "new" : "exists");
    if (listing && token) return list(s);
    if (get && !strcmp(url,"/tf/get")) return download(s);
    if (get) return reply(s,404,"无此操作");
    if (!strcmp(url,"/tf/upload") || !strcmp(url,"/tf/replace"))
        return upload(s,size,body,have,!strcmp(url,"/tf/replace"));
    if (size || have) return reply(s,400,"请求无效");
    const int type=kind(s.path);
    if (!strcmp(url,"/tf/mkdir")) {
        if (type!=0 || !folder(s.path)) return reply(s,409,"目录已存在或创建失败");
    } else if (!strcmp(url,"/tf/rename")) {
        if (!to || !resolve(to,s.other) || type<=0 || kind(s.other)!=0 || !move(s.path,s.other))
            return reply(s,409,"目标已存在或无法重命名");
    } else if (!strcmp(url,"/tf/delete")) {
        if (type<=0 || !erase(s.path,type==2)) return reply(s,409,"删除失败，仅可删除文件或空目录");
    } else return reply(s,404,"无此操作");
    s.changed=true;
    return reply(s,200,"完成");
}
}

#ifdef P4_SIM
void sandbox()
{
    root=fs::current_path()/"sim-tf";
    fs::create_directory(root);
    if (!fs::is_directory(root) || (GetFileAttributesW(root.c_str())&FILE_ATTRIBUTE_REPARSE_POINT))
        throw std::runtime_error("Invalid simulator storage root");
}
#endif

void handle(Session &s)
{
    s.header[0]=0;
    auto op=trace::begin({"system","files","file_request"},s.parent);
    bool ok=false;
#ifdef P4_SIM
    try { ok=dispatch(s,op); } catch (...) { reply(s,500,"本地模拟目录不可用"); }
#else
    ok=dispatch(s,op);
#endif
    trace::finish(op,ok ? ESP_OK : ESP_FAIL);
}
}
