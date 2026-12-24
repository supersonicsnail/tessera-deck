#include "deck_images.h"
#include "hex.h"
#include <cerrno>
#include <map>
#include <dirent.h>
#include <sys/stat.h>
#include <cstdlib>
#include <set>
#include <mutex>
#include <cstring>
#include <cstdio>
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

namespace {
std::mutex lock;
std::map<std::string,std::shared_ptr<const DeckImage>> images;
std::vector<uint8_t> staging;
std::string pending;
size_t expected=0;
uint32_t crc=0;
// An upload begun with "ack" (the host saw "imgAck":1) is paced like AD_OTA_DATA: lines of up to ImgChunk bytes, an
// answer every ImgAckBytes and at the end, and INVALID for the first refused line. The longest such line,
// "AD_IMG_DATA 319488 " and 1,024 hex digits, is 1,043 characters and fits main.cpp's line[1100].
// Without "ack" lines stay at 380 bytes (760 digits) and the panel answers only AD_IMG_END.
constexpr size_t ImgChunk=512,ImgAckBytes=2048;  // IMG_CHUNK, IMG_WINDOW in host/panel_serial.py
bool acking=false;
uint32_t crc32(const std::vector<uint8_t>& data) {
    uint32_t c=~0u;
    for(auto b:data){c^=b;for(int n=0;n<8;++n)c=(c>>1)^(0xedb88320u & (0u-(c&1)));}
    return ~c;
}
bool id_ok(const char* id) {
    if(strlen(id)!=15||strncmp(id,"im:",3))return false;
    for(int i=3;i<15;++i)if(hex_digit(id[i])<0)return false;
    return true;
}
// One additional 6x3 page of four-frame images can be in flight before its layout.
constexpr size_t CacheLimit=16*1024*1024, UploadLimit=CacheLimit+18*160*160*3*4;
constexpr size_t MaxBlob=7+4*(6+160*160*5);
std::string store;
std::map<std::string,uint32_t> last_used;  // insertion order, renewed when a layout uses the image (as on the host)
uint32_t use_tick=0;
uint32_t generation=0;  // bumped per insert: a full cache swaps one image for another without changing the count
size_t image_bytes(const DeckImage& image) {size_t bytes=0;for(auto& f:image.frames)bytes+=f.size();return bytes;}
size_t cache_bytes() {size_t bytes=0;for(auto& pair:images)bytes+=image_bytes(*pair.second);return bytes;}
// Caller holds `lock`. Drops the oldest image that `keep` does not name and, when `idle_only`, no tile shows.
bool evict_oldest(const std::set<std::string>& keep,bool idle_only,const std::string& spare) {
    auto victim=images.end();
    for(auto it=images.begin();it!=images.end();++it) {
        if(it->first==spare||keep.count(it->first)||(idle_only&&it->second.use_count()!=1))continue;
        if(victim==images.end()||last_used[it->first]<last_used[victim->first])victim=it;
    }
    if(victim==images.end())return false;
    last_used.erase(victim->first);images.erase(victim);
    return true;
}
// Caller holds `lock`. Normal eviction waits for the layout (deck_image_keep), which is when the host forgets
// images too; here only an upload past UploadLimit evicts, the least recently used that no tile shows.
bool admit(const std::string& id,const std::shared_ptr<const DeckImage>& image) {
    const size_t incoming=image_bytes(*image);
    if(incoming>CacheLimit)return false;
    auto same=images.find(id);
    const size_t replaced=same==images.end()?0:image_bytes(*same->second);  // a replacement frees its predecessor
    while(cache_bytes()-replaced+incoming>UploadLimit || (!replaced && images.size()>=1024))if(!evict_oldest({},true,id))return false;
    images[id]=image;last_used[id]=++use_tick;++generation;
    return true;
}
std::shared_ptr<DeckImage> decode(const std::vector<uint8_t>& staging,uint32_t crc) {
    const size_t expected=staging.size();
    if(expected<7||crc32(staging)!=crc||memcmp(staging.data(),"ADI1",4))return {};
    const int w=staging[4],h=staging[5],count=staging[6];
    if(w<1||w>160||h<1||h>160||count<1||count>4)return {};
    auto image=std::make_shared<DeckImage>();image->width=w;image->height=h;
    size_t at=7;
    for(int f=0;f<count;++f) {
        if(at+6>expected)return {};
        uint16_t duration=staging[at]|(staging[at+1]<<8);
        uint32_t len=0;for(int i=0;i<4;++i)len|=uint32_t(staging[at+2+i])<<(8*i);
        at+=6;
        if(duration<40||duration>60000||len%5||len>expected-at)return {};
        const size_t end=at+len;const size_t area=w*h;
        // LVGL RGB565A8 is a packed little-endian color plane followed by one alpha byte per pixel.
        std::vector<uint8_t> pixels(area*3);
        size_t pos=0;
        while(at<end) {
            const int run=staging[at++];
            if(!run||pos+run>area)return {};
            const uint16_t color=((staging[at+2]&248)<<8)|((staging[at+1]&252)<<3)|(staging[at]>>3);
            for(int n=0;n<run;++n,++pos) {
                pixels[pos*2]=color&255;
                pixels[pos*2+1]=color>>8;
                pixels[area*2+pos]=staging[at+3];
            }
            at+=4;
        }
        if(pos!=area)return {};
        image->frames.push_back(std::move(pixels));image->durations.push_back(duration);
    }
    return at==expected?image:nullptr;
}
// The flash cache is expendable. Publish only complete files, reclaiming an old
// entry on space pressure. Never hold the UI's image mutex during filesystem I/O.
bool drop_oldest_file() {
    DIR* dir=opendir(store.c_str());
    if(!dir)return false;
    std::string oldest;
    time_t stamp=0;
    while(auto* entry=readdir(dir)) {
        if(!id_ok(entry->d_name))continue;
        auto path=store+"/"+entry->d_name;
        struct stat info{};
        if(!stat(path.c_str(),&info)&&(oldest.empty()||info.st_mtime<stamp)){
            oldest=path;stamp=info.st_mtime;
        }
    }
    closedir(dir);
    return !oldest.empty()&&!remove(oldest.c_str());
}
void persist() {
    if(store.empty())return;
    const auto temp=store+"/pending",path=store+"/"+pending;
    do {
        FILE* file=fopen(temp.c_str(),"wb");
        if(!file)return;
        bool ok=fwrite(&crc,1,sizeof crc,file)==sizeof crc &&
                fwrite(staging.data(),1,expected,file)==expected;
        if(!fclose(file)&&ok&&!rename(temp.c_str(),path.c_str()))return;
        const int error=errno;
        remove(temp.c_str());
        if(error!=ENOSPC)return;
    } while(drop_oldest_file());
}
// Appends one AD_IMG_DATA line's hex digits at `offset`; false refuses the upload.
bool append(unsigned offset,const char* raw) {
    const size_t len=strlen(raw);
    if(pending.empty()||offset!=staging.size()||len%2||(acking&&!len)||len>(acking?2*ImgChunk:760)||staging.size()+len/2>expected)return false;
    for(size_t i=0;i<len;i+=2){int a=hex_digit(raw[i]),b=hex_digit(raw[i+1]);if(a<0||b<0)return false;staging.push_back((a<<4)|b);}
    return true;
}
}
std::shared_ptr<const DeckImage> deck_image_get(const char* id) {
    std::lock_guard<std::mutex> guard(lock);
    auto it=images.find(id);
    return it==images.end()?nullptr:it->second;
}
void deck_image_store(const std::string& directory) {store=directory;}
bool deck_image_restore(const char* id) {
    if(!id_ok(id))return false;
    if(deck_image_get(id))return true;
    if(store.empty())return false;
    const auto path=store+"/"+id;
    struct stat info{};
    if(stat(path.c_str(),&info)||info.st_size<11||size_t(info.st_size)>MaxBlob+4)return false;
    FILE* file=fopen(path.c_str(),"rb");
    if(!file)return false;
    uint32_t checksum;
    std::vector<uint8_t> blob(info.st_size-4);
    bool ok=fread(&checksum,1,4,file)==4&&fread(blob.data(),1,blob.size(),file)==blob.size();
    fclose(file);
    auto image=ok?decode(blob,checksum):nullptr;
    if(!image)return false;
    std::lock_guard<std::mutex> guard(lock);
    return admit(id,image);
}
size_t deck_image_cache_limit() {return CacheLimit;}
void deck_image_cache_stats(size_t* bytes,size_t* count) {
    std::lock_guard<std::mutex> guard(lock);
    if(bytes)*bytes=cache_bytes();
    if(count)*count=images.size();
}
void deck_image_keep(const std::vector<std::string>& ids) {
    std::lock_guard<std::mutex> guard(lock);
    std::set<std::string> keep;for(auto& id:ids)if(!id.compare(0,3,"im:"))keep.insert(id);
    for(auto& id:keep)if(images.count(id))last_used[id]=++use_tick;  // sorted, as push_assets moves them to the end
    while(cache_bytes()>CacheLimit&&evict_oldest(keep,false,"")){}
}
uint32_t deck_image_generation() {
    std::lock_guard<std::mutex> guard(lock);
    return generation;
}
void deck_image_cancel() {
    pending.clear();std::vector<uint8_t>().swap(staging);expected=0;acking=false;
}
void deck_image_bytes(unsigned offset,const uint8_t* data,size_t length,std::string& response) {
    if(pending.empty()||!acking||offset!=staging.size()||!length||staging.size()+length>expected) {
        pending.clear();acking=false;response="AD_IMG_DATA INVALID";return;
    }
    staging.insert(staging.end(),data,data+length);
    response="AD_IMG_DATA OK "+std::to_string(staging.size());
}
bool deck_image_command(const char* line,std::string& response) {
    if(!strncmp(line,"AD_IMG_HAS ",11)) {
        response=deck_image_restore(line+11)?"AD_IMG_HAS OK":"AD_IMG_HAS MISS";
    } else if(!strncmp(line,"AD_IMG_BEGIN ",13)) {
        char id[32]{},mode[4]{},extra;unsigned length=0,checksum=0;
        pending.clear();staging.clear();expected=0;
        const int fields=sscanf(line+13,"%31s %u %u %3s %c",id,&length,&checksum,mode,&extra);
        acking=fields==4&&!strcmp(mode,"ack");  // a refused upload with "ack" still answers its first line
        if((fields==3||acking)&&id_ok(id)&&length>=7&&length<=MaxBlob) {
            pending=id;expected=length;crc=checksum;staging.reserve(length);
        }
    } else if(!strncmp(line,"AD_IMG_DATA ",12)) {
        unsigned offset=0;int consumed=0;
        const bool parsed=sscanf(line+12,"%u %n",&offset,&consumed)==1;
        if(!acking) {  // an unreadable line is skipped, as before "ack"
            if(parsed&&!append(offset,line+12+consumed))pending.clear();
        } else if(parsed&&append(offset,line+12+consumed)) {
            if(staging.size()%ImgAckBytes==0||staging.size()==expected)response="AD_IMG_DATA OK "+std::to_string(staging.size());
        } else {
            pending.clear();acking=false;response="AD_IMG_DATA INVALID";
        }
    } else if(!strcmp(line,"AD_IMG_END")) {
        auto image=pending.empty()?nullptr:decode(staging,crc);
        bool full=false;
        if(image) {
            std::lock_guard<std::mutex> guard(lock);
            full=!admit(pending,image);
            if(!full)response="AD_IMG_END OK "+pending;
        }
        if(image&&!full)persist();
        if(response.empty())response=full?"AD_IMG_END FULL":"AD_IMG_END INVALID";
        deck_image_cancel();
    } else return false;
    return true;
}
