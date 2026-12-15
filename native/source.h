#pragma once
#include "CaptionLogs.h"
#include <charconv>
#include <cmath>
#include <algorithm>
#include <vector>
#include <string_view>

namespace source {
namespace fs=std::filesystem;
struct File {
    fs::path path;
    unsigned long long size=0,stamp=0;
    bool load(const fs::path& input) {
        if(!caption_logs::plain_path(input))return false;
        WIN32_FILE_ATTRIBUTE_DATA data{};
        if(!GetFileAttributesExW(input.c_str(),GetFileExInfoStandard,&data) ||
           data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)return false;
        path=input;
        size=(static_cast<unsigned long long>(data.nFileSizeHigh)<<32)|data.nFileSizeLow;
        stamp=(static_cast<unsigned long long>(data.ftLastWriteTime.dwHighDateTime)<<32)|data.ftLastWriteTime.dwLowDateTime;
        return true;
    }
    bool operator==(const File& b) const {
        return size==b.size && stamp==b.stamp && path==b.path;
    }
};
struct Clip {
    File file;
    int layer,start,end;
    long long ms;
    bool video,selected;
    bool operator==(const Clip& b)const{
        return file==b.file && layer==b.layer && start==b.start && end==b.end && ms==b.ms && video==b.video;
    }
};
struct Scan {
    EDIT_INFO info{};
    int first=0,last=INT_MAX,scene=-1,rate=0,scale=0;
    bool unsafe=false;
    std::vector<Clip> clips;
};
inline void collect(void* data,EDIT_SECTION* edit) {
    auto& s=*static_cast<Scan*>(data);
    try{
        auto& info=s.info;
        s.scene=info.scene_id;s.rate=info.rate;s.scale=info.scale;
        if(s.rate<=0||s.scale<=0||info.layer_max>1000){s.unsafe=true;return;}
        const int stop=std::min(s.last,info.frame_max);
        int count=0;
        std::vector<OBJECT_HANDLE> selected;
        for(int i=0;i<edit->get_selected_object_num();++i)selected.push_back(edit->get_selected_object(i));
        for(int layer=0;layer<=info.layer_max;++layer){
            for(int f=s.first;f<=stop;){
                auto o=edit->find_object(layer,f);
                if(!o)break;
                auto p=edit->get_object_layer_frame(o);
                if(p.start>stop)break;
                if(++count>10000||p.end<f||p.end==INT_MAX){s.unsafe=true;return;}
                f=p.end+1;
                bool media=false;
                for(auto effect:{L"動画ファイル",L"音声ファイル"}){
                    int n=edit->count_object_effect(o,effect);
                    if(!n)continue;
                    media=true;
                    auto item=[&](LPCWSTR key){auto v=edit->get_object_item_value(o,effect,key);return std::string(v?v:"");};
                    auto value=item(L"再生位置");
                    double seconds=0;
                    auto parsed=std::from_chars(value.data(),value.data()+value.size(),seconds);
                    File file;
                    if(n!=1||edit->get_object_section_num(o)!=1||item(L"再生速度")!="100.00"||
                       item(L"ループ再生")!="0"||parsed.ec!=std::errc{}||
                       std::string_view(parsed.ptr)!=",0.000,再生範囲,0"||!(seconds>=0&&seconds<36000)||
                       !file.load(fs::u8path(item(L"ファイル")).lexically_normal())){
                        s.unsafe=true;continue;
                    }
                    s.clips.push_back({file,layer,p.start,p.end,std::llround(seconds*1000),
                        wcscmp(effect,L"動画ファイル")==0,std::find(selected.begin(),selected.end(),o)!=selected.end()});
                }
                if(!media&&!edit->count_object_effect(o,L"テキスト"))s.unsafe=true;
            }
        }
    }catch(...){s.unsafe=true;s.clips.clear();}
}
inline bool aligned(const Scan& s,File& file,long long& numerator){
    if(s.unsafe||s.clips.empty())return false;
    int through=s.first-1;
    auto clips=s.clips;
    std::sort(clips.begin(),clips.end(),[](const Clip&a,const Clip&b){return a.start<b.start;});
    for(auto& c:clips){
        if(c.start>through+1 || c.start<0 || s.last>10000000 || s.scale>10000000)return false;
        auto t=c.ms*s.rate+1000LL*(s.first-c.start)*s.scale;
        if(t<0 || (!file.path.empty()&&(!(file==c.file)||t!=numerator)))return false;
        file=c.file;numerator=t;through=std::max(through,c.end);
    }
    return through>=s.last;
}
}
