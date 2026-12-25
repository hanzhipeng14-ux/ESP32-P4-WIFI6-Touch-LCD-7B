// Windows services only. Map layout, input actions and settings belong to Remote/features/map/Cruise.inc.
#include <winhttp.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <future>
#include <atomic>
#include <cmath>
#include <ctime>
#include <cstring>
#include <vector>
#include <direct.h>
#include "esp_heap_caps.h"
#pragma comment(lib,"windowscodecs.lib")
#pragma comment(lib,"ole32.lib")
#pragma comment(lib,"winhttp.lib")
static int64_t esp_timer_get_time(){return GetTickCount64()*1000LL;}
namespace diagnostics {
struct Fix { double lat{},lon{},speed{-1},course{-1},accuracy{-1}; int64_t stamp{}; };
struct Snapshot { char row[7][100]; Fix fix; int64_t stamp{}; };
static int64_t gpsFreshUs(){return 3500000;}
}
namespace desktop {
static std::string folder(){
    char dir[MAX_PATH]{};
    auto n=GetEnvironmentVariableA("LOCALAPPDATA",dir,sizeof dir);
    if(!n||n>=sizeof dir)return {};
    auto path=std::string(dir)+"\\P4JK-Pro";
    _mkdir(path.c_str());return path;
}
static bool store(const char *key,const void *src,size_t length){
    if(folder().empty())return false;
    auto path=folder()+"\\"+key+".bin",tmp=path+".tmp";
    DATA_BLOB in{(DWORD)length,(BYTE*)src},out{};
    if(!CryptProtectData(&in,nullptr,nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&out))return false;
    auto f=fopen(tmp.c_str(),"wb");
    bool ok=f&&fwrite(out.pbData,1,out.cbData,f)==out.cbData;
    if(f&&fclose(f))ok=false;
    LocalFree(out.pbData);
    return ok&&MoveFileExA(tmp.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH);
}
static bool read(const char *key,void *dst,size_t length){
    if(folder().empty())return false;
    auto f=fopen((folder()+"\\"+key+".bin").c_str(),"rb");
    if(!f)return false;
    BYTE bytes[4096];auto n=fread(bytes,1,sizeof bytes,f);fclose(f);
    DATA_BLOB in{(DWORD)n,bytes},out{};
    if(!CryptUnprotectData(&in,nullptr,nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&out))return false;
    bool ok=out.cbData==length;
    if(ok)memcpy(dst,out.pbData,length);
    SecureZeroMemory(out.pbData,out.cbData);LocalFree(out.pbData);return ok;
}
struct Handle {
    HINTERNET h;
    ~Handle(){if(h)WinHttpCloseHandle(h);}
};
static int download(const char *url,uint8_t *buf,int cap){
    std::wstring u;while(*url)u+=wchar_t(*url++);
    auto at=u.find(L'/',8);if(at==std::wstring::npos)return 0;
    Handle session{WinHttpOpen(L"P4JK/1",WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,nullptr,nullptr,0)};
    if(!session.h)return 0;
    WinHttpSetTimeouts(session.h,4000,4000,4000,4000);
    Handle server{WinHttpConnect(session.h,u.substr(8,at-8).c_str(),443,0)};
    if(!server.h)return 0;
    Handle req{WinHttpOpenRequest(server.h,L"GET",u.c_str()+at,nullptr,nullptr,nullptr,WINHTTP_FLAG_SECURE)};
    DWORD policy=WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    if(!req.h||!WinHttpSetOption(req.h,WINHTTP_OPTION_REDIRECT_POLICY,&policy,sizeof policy)||
        !WinHttpSendRequest(req.h,nullptr,0,nullptr,0,0,0)||!WinHttpReceiveResponse(req.h,nullptr))return 0;
    DWORD status=0,n=sizeof status;
    if(!WinHttpQueryHeaders(req.h,WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER,nullptr,&status,&n,nullptr)||status!=200)return 0;
    int size=0;
    while(size<cap&&WinHttpReadData(req.h,buf+size,cap-size,&n)){
        if(!n)return size;
        size+=n;
    }
    return 0;
}
static bool decode(uint8_t *src,int len,uint16_t *dst,bool overlay){
    using Microsoft::WRL::ComPtr;
    if(len<8)return false;
    ComPtr<IWICImagingFactory> factory;ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> dec;ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> conv;UINT w,h;
    std::vector<BYTE> pixels(262144);
    if(FAILED(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&factory)))||
       FAILED(factory->CreateStream(&stream))||FAILED(stream->InitializeFromMemory(src,len))||
       FAILED(factory->CreateDecoderFromStream(stream.Get(),nullptr,WICDecodeMetadataCacheOnLoad,&dec))||
       FAILED(dec->GetFrame(0,&frame))||FAILED(frame->GetSize(&w,&h))||w!=256||h!=256||
       FAILED(factory->CreateFormatConverter(&conv))||
       FAILED(conv->Initialize(frame.Get(),GUID_WICPixelFormat32bppRGBA,WICBitmapDitherTypeNone,nullptr,0,WICBitmapPaletteTypeCustom))||
       FAILED(conv->CopyPixels(nullptr,1024,262144,pixels.data())))return false;
    for(int i=0;i<65536;i++){
        auto c=pixels.data()+4*i;
        if(!overlay||c[3]>115)dst[i]=((c[0]>>3)<<11)|((c[1]>>2)<<5)|(c[2]>>3);
    }
    return true;
}
}
