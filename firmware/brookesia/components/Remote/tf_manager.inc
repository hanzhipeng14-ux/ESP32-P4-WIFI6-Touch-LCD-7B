// Included by mirror.c. HTTP callbacks run on the single server task.
#include "board_storage.h"
#include <dirent.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include "esp_heap_caps.h"

static atomic_flag card_owner=ATOMIC_FLAG_INIT;
bool p4_card_take(void){
    return !atomic_flag_test_and_set(&card_owner);
}
void p4_card_release(void){
    atomic_flag_clear(&card_owner);
}

#define TF_ROOT BOARD_SD_MOUNT_POINT
#define TF_PATH 512
#define TF_BLOCK 4096
static bool tf_valid(const char *s){
    if(!*s)return true;
    if(*s!='/')return false;
    while(*s){
        const char *name=++s;
        while(*s&&*s!='/'){
            if((unsigned char)*s<32||strchr("\\:*?\"<>|",*s))return false;
            s++;
        }
        if(name==s||s-name>255||s[-1]=='.'||s[-1]==' '||*name==' ')return false;
    }
    return true;
}
static bool tf_recv(httpd_req_t *r,void *dst,size_t n){
    char *b=dst;
    while(n&&enabled){
        int m=httpd_req_recv(r,b,n);
        if(m<=0)return false;
        b+=m;n-=m;last=now_ms();
    }
    return !n;
}
static esp_err_t tf_fail(httpd_req_t *r,const char *status,const char *reason){
    httpd_resp_set_status(r,status);
    httpd_resp_set_type(r,"text/plain; charset=utf-8");
    httpd_resp_set_hdr(r,"Connection","close");
    httpd_resp_sendstr(r,reason);
    return ESP_FAIL; // Discard any unread upload bytes.
}
static esp_err_t tf_io_error(httpd_req_t *r){
    return tf_fail(r,"500 Internal Server Error","TF 读写失败，请检查卡、剩余空间和文件名");
}
static esp_err_t tf_list(httpd_req_t *r,const char *path){
    DIR *dir=opendir(path);
    if(!dir)return tf_fail(r,"404 Not Found","无法打开文件夹");
    httpd_resp_set_type(r,"application/x-ndjson; charset=utf-8");
    bool ok=true;
    char full[TF_PATH+256],line[384];
    while(enabled){
        errno=0;
        struct dirent *de=readdir(dir);
        if(!de){ok=!errno;break;}
        if(!strcmp(de->d_name,".")||!strcmp(de->d_name,".."))continue;
        if(strpbrk(de->d_name,"\"\\\r\n")){ok=false;break;}
        snprintf(full,sizeof full,"%s/%s",path,de->d_name);
        struct stat st;
        if(stat(full,&st)){ok=false;break;}
        int n=snprintf(line,sizeof line,"[\"%s\",%d,%llu]\n",de->d_name,S_ISDIR(st.st_mode)?1:0,(unsigned long long)st.st_size);
        if(n<0||n>=(int)sizeof line||httpd_resp_send_chunk(r,line,n)!=ESP_OK){ok=false;break;}
        last=now_ms();
    }
    closedir(dir);
    if(!ok||!enabled)return ESP_FAIL;
    if(httpd_resp_sendstr_chunk(r,"[]\n")!=ESP_OK)return ESP_FAIL;
    return httpd_resp_send_chunk(r,NULL,0);
}
static esp_err_t tf_transfer(httpd_req_t *r,const char *src,const char *dst,size_t left){
    FILE *infile=NULL;
    int fd=-1;
    char tmp[TF_PATH+16];
    // stdio/VFS owns the SD transfer; this is an HTTP staging buffer, not a DMA descriptor.
    uint8_t *buf=heap_caps_malloc_prefer(TF_BLOCK,2,
        MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT,MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
    if(!buf)return tf_fail(r,"503 Service Unavailable","可用内存不足");
    bool ok=true;
    if(src){
        struct stat st;
        if(stat(src,&st)||!S_ISREG(st.st_mode)||st.st_size<0||!(infile=fopen(src,"rb"))){
            free(buf);return tf_fail(r,"404 Not Found","无法读取文件");
        }
        left=(size_t)st.st_size;
    }
    if(dst){
        int parent=(int)(strrchr(dst,'/')-dst);
        snprintf(tmp,sizeof tmp,"%.*s/P%07x.TMP",parent,dst,(unsigned)(esp_random()&0xfffffff));
        fd=open(tmp,O_WRONLY|O_CREAT|O_EXCL,0600);
        if(fd<0)ok=false;
    }else httpd_resp_set_type(r,"application/octet-stream");
    unsigned count=0;
    while(ok&&enabled&&left){
        size_t n=left>TF_BLOCK?TF_BLOCK:left;
        ok=infile?fread(buf,1,n,infile)==n:tf_recv(r,buf,n);
        if(!ok)break;
        ok=dst?write(fd,buf,n)==(ssize_t)n:httpd_resp_send_chunk(r,(char*)buf,n)==ESP_OK;
        left-=n;last=now_ms();
        if(!(++count%32))vTaskDelay(1);
    }
    if(infile&&fclose(infile))ok=false;
    free(buf);
    ok=ok&&enabled&&!left;
    if(!dst)return ok?httpd_resp_send_chunk(r,NULL,0):ESP_FAIL;
    if(fd>=0){
        if(close(fd))ok=false;
        struct stat st;
        if(ok&&(stat(dst,&st)==0||errno!=ENOENT||rename(tmp,dst)))ok=false;
        if(!ok)unlink(tmp);
    }
    return ok?httpd_resp_sendstr(r,"OK"):tf_io_error(r);
}
static esp_err_t tf_dispatch(httpd_req_t *r,const char *op,char *a,char *b,size_t bytes){
    if(board_sdcard_mount()!=ESP_OK)return tf_fail(r,"503 Service Unavailable","TF 卡未挂载，请检查插卡状态");
    if(!strcmp(op,"list"))return tf_list(r,a);
    if(!strcmp(op,"read"))return tf_transfer(r,a,NULL,0);
    if(!strcmp(op,"delete")){
        struct stat st;
        if(stat(a,&st)||(S_ISDIR(st.st_mode)?rmdir(a):unlink(a)))
            return tf_fail(r,"409 Conflict","删除失败，请确认文件未被占用且目录为空");
        return httpd_resp_sendstr(r,"OK");
    }
    bool copy=!strcmp(op,"copy");
    char *target=copy?b:a;
    struct stat st;
    if(!stat(target,&st))return tf_fail(r,"409 Conflict","同名项已存在，未覆盖");
    if(errno!=ENOENT)return tf_io_error(r);
    if(!strcmp(op,"mkdir"))return mkdir(a,0755)?tf_io_error(r):httpd_resp_sendstr(r,"OK");
    return tf_transfer(r,copy?a:NULL,target,bytes);
}
static esp_err_t tf_serve(httpd_req_t *r){
    char key[40],op[12],a[TF_PATH]=TF_ROOT,b[TF_PATH]=TF_ROOT;
    httpd_resp_set_hdr(r,"Cache-Control","no-store");
    if(!enabled||!paired||httpd_req_get_hdr_value_str(r,"X-P4",key,sizeof key)!=ESP_OK||strcmp(key,token))
        return tf_fail(r,"403 Forbidden","配对失效，请重新开启镜像");
    uint8_t sizes[4];
    if(httpd_req_get_hdr_value_str(r,"X-Op",op,sizeof op)!=ESP_OK||
       (strcmp(op,"list")&&strcmp(op,"read")&&strcmp(op,"mkdir")&&strcmp(op,"delete")&&strcmp(op,"upload")&&strcmp(op,"copy"))||
       r->content_len<4||!tf_recv(r,sizes,4))
        return tf_fail(r,"400 Bad Request","无效操作");
    size_t n=sizes[0]*256u+sizes[1],m=sizes[2]*256u+sizes[3],base=strlen(TF_ROOT);
    if(n+base>=sizeof a||m+base>=sizeof b||n+m+4>r->content_len||
       (!n&&strcmp(op,"list"))||((m!=0)!=(!strcmp(op,"copy")))||
       (r->content_len!=n+m+4&&strcmp(op,"upload"))||
       !tf_recv(r,a+base,n)||!tf_recv(r,b+base,m)||strlen(a)!=n+base||strlen(b)!=m+base||
       !tf_valid(a+base)||!tf_valid(b+base))
        return tf_fail(r,"400 Bad Request","路径过长或包含无效字符");
    if(!p4_card_take())return tf_fail(r,"423 Locked","地图或村界正在使用 TF 卡，请稍后重试");
    p4CardIoWrite=strcmp(op,"read")&&strcmp(op,"list"); // upload/copy/delete/mkdir 视为写
    p4CardIoAt=now_ms();
    esp_err_t result=tf_dispatch(r,op,a,b,r->content_len-4-n-m);
    p4CardIoAt=now_ms();
    p4_card_release();last=now_ms();
    return result;
}
