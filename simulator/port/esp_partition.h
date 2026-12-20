#pragma once
#include <fstream>
#include <vector>
#include <cstring>
#include <filesystem>
#include <windows.h>
constexpr int ESP_PARTITION_TYPE_DATA=1, ESP_PARTITION_SUBTYPE_ANY=255, ESP_OK=0;
struct esp_partition_t {size_t size; std::vector<unsigned char> bytes;};
inline const esp_partition_t *esp_partition_find_first(int,int,const char *name){
    if(std::strcmp(name,"cnfont")) return nullptr;
    static esp_partition_t font{};
    if(!font.size){
        wchar_t path[MAX_PATH]{};
        GetModuleFileNameW(nullptr,path,MAX_PATH);
        std::ifstream f(std::filesystem::path(path).parent_path()/L"cn22.asset",std::ios::binary);
        font.bytes.resize(7551962);
        if(!f.read(reinterpret_cast<char*>(font.bytes.data()),font.bytes.size())) return nullptr;
        font.size=font.bytes.size();
    }
    return &font;
}
inline int esp_partition_read(const esp_partition_t *p,size_t pos,void *dst,size_t n){
    if(!p || pos>p->size || n>p->size-pos) return -1;
    std::memcpy(dst,p->bytes.data()+pos,n);
    return ESP_OK;
}
