#include "./file_selector.h"
#include "./folder_delete.h"
#include "./pinyin_table.h"
#include "filetypes/open_doc.h"
#include "filetypes/epub/epub_metadata.h"
#include "reader/system_styling.h"
#include "sys/filesystem.h"
#include "sys/screen.h"
#include "sys/keymap.h"
#include "util/sdl_pointer.h"
#include "util/sdl_font_cache.h"
#include "util/throttled.h"
#include "extern/rotozoom/SDL_rotozoom.h"
#include <SDL/SDL_image.h>
#include <libxml/tree.h>
#include <libxml/parser.h>
#include <zip.h>
#include <algorithm>
#include <cmath>
#include <random>
#include <unordered_map>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iomanip>
#include <cstdio>
#include <ctime>
#include <chrono>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {
using Path = std::filesystem::path;
constexpr size_t PAGE_SIZE = 8;
constexpr size_t MAX_RESOURCE = 8 * 1024 * 1024;
std::string attr(xmlNodePtr node, const char* key) {
    xmlChar* raw = xmlGetProp(node, BAD_CAST key);
    if (!raw) return {};
    std::string result(reinterpret_cast<char*>(raw)); xmlFree(raw); return result;
}
std::vector<char> zip_data(zip_t* zip, const std::string& path, size_t max_size) {
    zip_stat_t stat; zip_stat_init(&stat);
    if (zip_stat(zip, path.c_str(), 0, &stat) != 0 || stat.size == 0 || stat.size > max_size) return {};
    zip_file_t* f = zip_fopen(zip, path.c_str(), 0); if (!f) return {};
    std::vector<char> data(static_cast<size_t>(stat.size)); size_t total = 0;
    while (total < data.size()) { auto n = zip_fread(f, data.data()+total, data.size()-total); if (n <= 0) break; total += static_cast<size_t>(n); }
    zip_fclose(f); if (total != data.size()) return {}; return data;
}
void find_cover_id(xmlNodePtr n, std::string& id) {
    for (; n; n=n->next) {
        if (n->type == XML_ELEMENT_NODE && xmlStrEqual(n->name, BAD_CAST "meta") && attr(n,"name") == "cover") id = attr(n,"content");
        find_cover_id(n->children,id);
    }
}
std::string cover_path(zip_t* zip) {
    auto container = zip_data(zip, EPUB_CONTAINER_PATH, 1024*1024); if (container.empty()) return {};
    container.push_back(0); auto root = epub_parse_rootfile_path(container.data()); if (root.empty()) return {};
    auto package = zip_data(zip, root, 4*1024*1024); if (package.empty()) return {};
    package.push_back(0); PackageContents parsed;
    if (!epub_parse_package_contents(root, package.data(), parsed)) return {};
    for (const auto& pair: parsed.id_to_manifest_item) {
        const auto& item = pair.second;
        if (item.properties.find("cover-image") != std::string::npos) return item.href_absolute;
    }
    std::string id;
    xmlDocPtr doc = xmlReadMemory(package.data(), static_cast<int>(package.size()-1), nullptr, nullptr, XML_PARSE_NONET | XML_PARSE_NOERROR | XML_PARSE_NOWARNING);
    if (doc) { find_cover_id(xmlDocGetRootElement(doc), id); xmlFreeDoc(doc); }
    auto it = parsed.id_to_manifest_item.find(id);
    if (it != parsed.id_to_manifest_item.end()) return it->second.href_absolute;
    return {};
}
surface_unique_ptr load_cover(const Path& path, int max_w, int max_h) {
    if (path.extension() != ".epub" && path.extension() != ".EPUB") return {};
    int err = 0; zip_t* z = zip_open(path.c_str(), ZIP_RDONLY, &err); if (!z) return {};
    auto name = cover_path(z); auto bytes = name.empty() ? std::vector<char>{} : zip_data(z,name,MAX_RESOURCE); zip_close(z);
    if (bytes.empty()) return {};
    SDL_RWops* rw = SDL_RWFromConstMem(bytes.data(), static_cast<int>(bytes.size())); if (!rw) return {};
    surface_unique_ptr src(IMG_Load_RW(rw,1)); if (!src || src->w <= 0 || src->h <= 0 || src->w > 8000 || src->h > 8000) return {};
    double scale = std::min(double(max_w)/src->w, double(max_h)/src->h);
    return surface_unique_ptr(zoomSurface(src.get(),scale,scale,SMOOTHING_ON));
}
}
struct FSState {
    Path path, home_path, favorites_file, last_book; std::vector<FSEntry> entries; std::vector<Path> targets, favorites;
    std::vector<std::pair<std::string,Path>> folder_tabs; size_t tab_index=0, cursor=0, page=0;
    bool done=false, dirty=true, favorites_tab=false, recent_tab=false, favorite_menu=false, favorite_save_failed=false;
    bool show_home=true; int home_selection=1;
    int random_phase=0; uint32_t random_started=0, random_last_step=0;
    size_t random_original=0; Path random_target_path, random_original_path; bool random_original_favorites=false, random_original_recent=false, random_original_home=false;
    std::vector<Path> random_display_books; std::unordered_map<std::string,surface_unique_ptr> random_cover_cache;
    bool delete_confirm=false, delete_failed=false, exit_confirm=false;
    int exit_menu_index=0;
    uint32_t status_last_check=0;
    std::string status_time="--:--", status_battery="--%", daily_quote;
    std::vector<std::string> daily_quotes;
    int battery_percent=-1;
    int favorite_menu_index=0; SystemStyling& styling; Throttled throttle{250,100};
    std::vector<surface_unique_ptr> covers;
    Path home_cover_path; surface_unique_ptr home_cover; bool home_cover_loaded=false;
    std::function<std::pair<std::string,std::string>()> home_status;
    std::function<std::vector<std::pair<std::string,std::string>>()> recent_provider;
    std::vector<std::pair<std::string,std::string>> recent_books;
    std::function<void(const Path&)> selected, focus;
    FSState(Path p,SystemStyling& s,Path f):path(std::move(p)),favorites_file(std::move(f)),styling(s) {
        std::ifstream in(favorites_file); std::string name;
        while (in >> std::quoted(name)) if (!name.empty()) favorites.emplace_back(name);
        std::ifstream quotes("resources/daily_quotes.txt"); std::string line;
        while (std::getline(quotes,line)) {if (!line.empty() && line.back()=='\r') line.pop_back(); if (!line.empty()) daily_quotes.push_back(line);}
        if (daily_quotes.empty()) daily_quotes.push_back("每一页，都值得慢慢读。");
        Path quote_file=favorites_file.parent_path()/"last_quote.txt";
        std::string previous; {std::ifstream previous_file(quote_file); std::getline(previous_file,previous);}
        std::vector<size_t> candidates;
        for (size_t i=0;i<daily_quotes.size();++i) if (daily_quotes[i]!=previous) candidates.push_back(i);
        if (candidates.empty()) candidates.push_back(0);
        auto seed=static_cast<unsigned>(std::chrono::high_resolution_clock::now().time_since_epoch().count()) ^ SDL_GetTicks();
        std::mt19937 generator(seed);
        daily_quote=daily_quotes[candidates[std::uniform_int_distribution<size_t>(0,candidates.size()-1)(generator)]];
        Path temp=quote_file; temp += ".tmp";
        {std::ofstream out(temp,std::ios::trunc); if (out && (out << daily_quote << '\n')) {out.close(); std::rename(temp.c_str(),quote_file.c_str());}}
    }
};
namespace {
bool update_status(FSState* s) {
    char clock[6]="--:--"; std::time_t now=std::time(nullptr); std::tm local{};
    if (localtime_r(&now,&local)!=nullptr) std::strftime(clock,sizeof(clock),"%H:%M",&local);
    int capacity=-1; std::error_code ec;
    for (const auto& entry:std::filesystem::directory_iterator("/sys/class/power_supply",ec)) {
        std::ifstream type(entry.path()/"type"); std::string kind; type >> kind;
        if (kind!="Battery") continue;
        std::ifstream value(entry.path()/"capacity"); int n=-1;
        if ((value >> n) && n>=0 && n<=100) {capacity=n; break;}
    }
    std::string battery=capacity>=0 ? std::to_string(capacity)+"%" : "--%";
    bool changed=s->status_time!=clock || s->status_battery!=battery;
    s->status_time=clock; s->status_battery=std::move(battery); s->battery_percent=capacity;
    if (changed) s->dirty=true;
    return changed;
}
std::string alphabetical_key(const std::string& name) {
    std::string key;
    for (size_t i=0; i<name.size();) {
        unsigned char first=static_cast<unsigned char>(name[i]);
        if (first < 0x80) {
            if (first >= 'A' && first <= 'Z') key.push_back(static_cast<char>(first-'A'+'a'));
            else if ((first >= 'a' && first <= 'z') || (first >= '0' && first <= '9')) key.push_back(static_cast<char>(first));
            ++i; continue;
        }
        size_t n = (first & 0xe0)==0xc0 ? 2 : (first & 0xf0)==0xe0 ? 3 : (first & 0xf8)==0xf0 ? 4 : 1;
        if (i+n > name.size()) n=1;
        uint32_t cp = n==2 ? first&0x1f : n==3 ? first&0x0f : n==4 ? first&0x07 : first;
        bool valid=n>1;
        for (size_t j=1;j<n;++j) { unsigned char c=static_cast<unsigned char>(name[i+j]); if ((c&0xc0)!=0x80) valid=false; cp=(cp<<6)|(c&0x3f); }
        if (valid && cp<=0xffff) {
            auto begin=std::begin(PINYIN_ENTRIES), end=std::end(PINYIN_ENTRIES);
            auto it=std::lower_bound(begin,end,cp,[](const PinyinEntry& e,uint32_t c){return e.code<c;});
            if (it!=end && it->code==cp) key+=it->roman;
            else if ((cp>=0x3400 && cp<=0x9fff)) { key+='~'; key.append(name,i,n); }
        } else if (valid) { key+='~'; key.append(name,i,n); }
        i+=n;
    }
    return key;
}
void refresh_folder_tabs(FSState* s) {
    s->folder_tabs.clear();
    for (const auto& e:directory_listing(s->home_path)) {
        if (!e.is_dir || e.name.empty() || e.name[0]=='.' || e.name=="__MACOSX") continue;
        s->folder_tabs.push_back({e.name,s->home_path/e.name});
    }
    std::stable_sort(s->folder_tabs.begin(),s->folder_tabs.end(),[](const auto& a,const auto& b) {
        auto ka=alphabetical_key(a.first), kb=alphabetical_key(b.first);
        return ka==kb ? a.first<b.first : ka<kb;
    });
}
void sync_tab_to_path(FSState* s) {
    s->favorites_tab=false; s->recent_tab=false; s->tab_index=0;
    for (size_t i=0;i<s->folder_tabs.size();++i) {
        auto rel=s->path.lexically_relative(s->folder_tabs[i].second);
        if (!rel.empty() && *rel.begin() != "..") {s->tab_index=i+3; return;}
    }
}
void refresh(FSState* s) {
    s->entries.clear(); s->targets.clear();
    std::vector<std::pair<FSEntry,Path>> items;
    if (s->recent_tab) {
        if (s->recent_provider) s->recent_books=s->recent_provider();
        for (const auto& entry:s->recent_books) {
            Path p(entry.first); std::error_code ec;
            if (std::filesystem::is_regular_file(p,ec)) items.push_back({FSEntry{p.filename().string(),false},p});
        }
    } else if (s->favorites_tab) {
        for (const auto& p:s->favorites) {
            std::error_code ec;
            if (std::filesystem::is_regular_file(p,ec)) items.push_back({FSEntry{p.filename().string(),false},p});
        }
    } else {
        for (const auto& e: directory_listing(s->path)) {
            if (e.name.compare(0, 2, "._") == 0 || e.name == ".DS_Store" || e.name == "__MACOSX") continue;
            if (e.is_dir || file_type_is_supported(e.name)) items.push_back({e,s->path/e.name});
        }
    }
    if (!s->recent_tab) std::stable_sort(items.begin(),items.end(),[](const auto& a,const auto& b) {
        if (a.first.is_dir != b.first.is_dir) return !a.first.is_dir;
        auto ka=alphabetical_key(a.first.name), kb=alphabetical_key(b.first.name);
        return ka == kb ? a.second.string() < b.second.string() : ka < kb;
    });
    for (const auto& item:items) { s->entries.push_back(item.first); s->targets.push_back(item.second); }
    if (!s->favorites_tab && !s->recent_tab && s->path.has_parent_path() && s->path != s->home_path && s->path != s->path.root_path()) {
        s->entries.push_back(FSEntry::directory("..")); s->targets.push_back(s->path.parent_path());
    }
    s->cursor=0; s->page=0; s->covers.clear(); s->dirty=true;
}
void focus(FSState* s) { if (!s->entries.empty() && s->focus) s->focus(s->targets[s->cursor]); }
bool save_favorites(FSState* s, const std::vector<Path>& favorites) {
    Path temp=s->favorites_file; temp += ".tmp";
    { std::ofstream out(temp, std::ios::trunc); if (!out) return false;
      for (const auto& p:favorites) out << std::quoted(p.string()) << "\n";
      out.flush(); if (!out) return false; }
    return std::rename(temp.c_str(),s->favorites_file.c_str())==0;
}
void toggle_favorite(FSState* s) {
    if (s->entries.empty() || s->entries[s->cursor].is_dir) return;
    Path target=s->targets[s->cursor]; auto next=s->favorites;
    auto it=std::find(next.begin(),next.end(),target);
    if (it==next.end()) next.push_back(target); else next.erase(it);
    if (!save_favorites(s,next)) { s->favorite_save_failed=true; s->dirty=true; return; }
    s->favorites=std::move(next); s->favorite_save_failed=false;
    if (s->favorites_tab) refresh(s); else s->dirty=true;
}
bool delete_selected_book(FSState* s) {
    if (s->entries.empty() || s->entries[s->cursor].is_dir) return false;
    const Path target=s->targets[s->cursor];
    const auto previous=s->favorites;
    auto next=previous;
    auto it=std::find(next.begin(),next.end(),target);
    bool was_favorite=it!=next.end();
    if (was_favorite) { next.erase(it); if (!save_favorites(s,next)) return false; }
    std::error_code ec;
    bool removed=std::filesystem::remove(target,ec);
    if (!removed || ec) { if (was_favorite) save_favorites(s,previous); return false; }
    s->favorites=std::move(next);
    size_t old_cursor=s->cursor;
    s->favorite_menu=false; s->delete_confirm=false; s->delete_failed=false;
    refresh(s);
    if (!s->entries.empty()) { s->cursor=std::min(old_cursor,s->entries.size()-1); s->page=s->cursor/PAGE_SIZE; }
    s->dirty=true;
    return true;
}
bool delete_selected_folder(FSState* s) {
    if (s->entries.empty() || !s->entries[s->cursor].is_dir || s->entries[s->cursor].name=="..") return false;
    auto next=s->favorites;
    if (!folder_delete::erase_folder(s->home_path,s->targets[s->cursor],next)) return false;
    if (next != s->favorites) {
        if (!save_favorites(s,next)) std::cerr << "Could not save updated favorites after deleting folder" << std::endl;
        s->favorites=std::move(next);
    }
    size_t old_cursor=s->cursor;
    s->favorite_menu=false; s->delete_confirm=false; s->delete_failed=false;
    refresh_folder_tabs(s); sync_tab_to_path(s); refresh(s);
    if (!s->entries.empty()) {s->cursor=std::min(old_cursor,s->entries.size()-1); s->page=s->cursor/PAGE_SIZE;}
    s->dirty=true;
    return true;
}
std::vector<Path> all_library_books(const Path& root) {
    std::vector<Path> books; std::error_code ec;
    std::filesystem::recursive_directory_iterator it(root,std::filesystem::directory_options::skip_permission_denied,ec), end;
    for (;it!=end;it.increment(ec)) {
        if (ec) {ec.clear(); continue;}
        auto name=it->path().filename().string();
        if (name.empty() || name[0]=='.' || name=="__MACOSX") {
            std::error_code type_error;
            if (it->is_directory(type_error)) it.disable_recursion_pending();
            continue;
        }
        std::error_code type_error;
        if (it->is_regular_file(type_error) && file_type_is_supported(it->path())) books.push_back(it->path());
    }
    return books;
}
void start_random_reading(FSState* s) {
    auto books=all_library_books(s->home_path);
    if (!books.empty()) {
        static std::mt19937 random(static_cast<unsigned>(std::time(nullptr)) ^ SDL_GetTicks());
        s->random_target_path=books[std::uniform_int_distribution<size_t>(0,books.size()-1)(random)];
        std::shuffle(books.begin(),books.end(),random);
        if (books.size()>16) books.resize(16);
        s->random_display_books=std::move(books); s->random_cover_cache.clear();
        s->random_original=s->cursor; s->random_original_path=s->path; s->random_original_favorites=s->favorites_tab;
        s->random_original_recent=s->recent_tab;
        s->random_original_home=s->show_home;
        s->show_home=false;
        s->random_started=s->random_last_step=SDL_GetTicks(); s->random_phase=1; s->dirty=true;
    }
}
void switch_tab(FSState* s, int direction) {
    size_t total=3+s->folder_tabs.size();
    s->tab_index=(s->tab_index+total+(direction<0 ? total-1 : 1))%total;
    s->favorites_tab=s->tab_index==1;
    s->recent_tab=s->tab_index==2;
    if (s->tab_index==0) s->path=s->home_path;
    else if (s->tab_index>=3) s->path=s->folder_tabs[s->tab_index-3].second;
    refresh(s);
}
void focus_if_file(FSState* s) { if (!s->entries.empty() && !s->entries[s->cursor].is_dir) focus(s); }

void change_cursor(FSState* s, size_t n) {
    if (s->entries.empty()) return; s->cursor=std::min(n,s->entries.size()-1);
    size_t newpage=s->cursor/PAGE_SIZE; if (newpage != s->page) {s->page=newpage; s->covers.clear();}
    s->dirty=true; focus(s);
}
void return_to_parent(FSState* s) {
    if (s->path == s->home_path) return;
    Path previous=s->path;
    s->path=previous.parent_path();
    sync_tab_to_path(s); refresh(s);
    for (size_t i=0;i<s->targets.size();++i) {
        if (s->targets[i]==previous) {change_cursor(s,i); return;}
    }
    focus_if_file(s);
}
void select_entry(FSState* s) {
    if (s->entries.empty()) return; auto e=s->entries[s->cursor];
    if (e.is_dir && e.name=="..") return_to_parent(s);
    else if (e.is_dir) { s->path=s->targets[s->cursor]; sync_tab_to_path(s); refresh(s); focus_if_file(s); }
    else if (s->selected) {s->last_book=s->targets[s->cursor]; s->selected(s->last_book);}
}
void fill(SDL_Surface* dst, int x,int y,int w,int h, Uint32 color) {
    SDL_Rect rect{static_cast<Sint16>(x),static_cast<Sint16>(y),static_cast<Uint16>(std::max(0,w)),static_cast<Uint16>(std::max(0,h))}; SDL_FillRect(dst,&rect,color);
}
void rounded_fill(SDL_Surface* dst, int x, int y, int w, int h, int radius, Uint32 color) {
    radius=std::min({radius,w/2,h/2});
    for (int row=0; row<h; ++row) {
        int dy=row<radius ? radius-row-1 : (row>=h-radius ? row-(h-radius) : 0);
        int inset=dy ? radius-static_cast<int>(std::sqrt(radius*radius-dy*dy)) : 0;
        fill(dst,x+inset,y+row,w-2*inset,1,color);
    }
}
void draw_rainbow_marquee(SDL_Surface* dst, uint32_t elapsed) {
    const int w=dst->w, h=dst->h, glow_width=24;
    const int perimeter=2*(w+h); if (w<glow_width*2 || h<glow_width*2 || dst->format->BytesPerPixel!=4) return;
    if (SDL_LockSurface(dst)!=0) return;
    const int head=static_cast<int>((static_cast<uint64_t>(elapsed)*perimeter/1250)%perimeter);
    SDL_PixelFormat* format=dst->format;
    const Uint32 masks=format->Rmask|format->Gmask|format->Bmask;
    auto pixel=[&](int x,int y) {
        int distance=std::min({x,y,w-1-x,h-1-y});
        if (distance>=glow_width) return;
        int p;
        if (distance==y) p=x;
        else if (distance==w-1-x) p=w+y;
        else if (distance==h-1-y) p=w+h+(w-1-x);
        else p=2*w+h+(h-1-y);
        int hue=((p-head+perimeter)*1536/perimeter)%1536, region=hue/256, f=hue%256;
        int r=0,g=0,b=0;
        switch(region) {
            case 0:r=255;g=f;break; case 1:r=255-f;g=255;break;
            case 2:g=255;b=f;break; case 3:g=255-f;b=255;break;
            case 4:r=f;b=255;break; default:r=255;b=255-f;break;
        }
        int behind=(head-p+perimeter)%perimeter, tail=std::max(1,perimeter/3);
        int light=behind<tail ? 155+100*(tail-behind)/tail : 155;
        r=r*light/255; g=g*light/255; b=b*light/255;
        int edge=glow_width-distance;
        int alpha=distance<7 ? 238 : 200*edge*edge/((glow_width-7)*(glow_width-7));
        Uint32* row=reinterpret_cast<Uint32*>(static_cast<Uint8*>(dst->pixels)+y*dst->pitch);
        Uint32 raw=row[x];
        int old_r=((raw&format->Rmask)>>format->Rshift)<<format->Rloss;
        int old_g=((raw&format->Gmask)>>format->Gshift)<<format->Gloss;
        int old_b=((raw&format->Bmask)>>format->Bshift)<<format->Bloss;
        int nr=(r*alpha+old_r*(255-alpha))/255;
        int ng=(g*alpha+old_g*(255-alpha))/255;
        int nb=(b*alpha+old_b*(255-alpha))/255;
        row[x]=(raw&~masks)|((static_cast<Uint32>(nr)>>format->Rloss)<<format->Rshift)|
            ((static_cast<Uint32>(ng)>>format->Gloss)<<format->Gshift)|((static_cast<Uint32>(nb)>>format->Bloss)<<format->Bshift);
    };
    for (int y=0;y<glow_width;++y) for (int x=0;x<w;++x) {pixel(x,y);pixel(x,h-1-y);}
    for (int y=glow_width;y<h-glow_width;++y) for (int x=0;x<glow_width;++x) {pixel(x,y);pixel(w-1-x,y);}
    SDL_UnlockSurface(dst);
}
void draw_book_glow(SDL_Surface* dst, int cx, int cy, int w, int h, uint32_t elapsed) {
    if (dst->format->BytesPerPixel!=4 || SDL_LockSurface(dst)!=0) return;
    SDL_PixelFormat* f=dst->format;
    const Uint32 masks=f->Rmask|f->Gmask|f->Bmask;
    const float rx=w*.9f, ry=h*.77f;
    const float strength=0.36f+0.035f*std::sin(elapsed*0.004f);
    int left=std::max(0,static_cast<int>(cx-rx)), right=std::min(dst->w,static_cast<int>(cx+rx)+1);
    int top=std::max(0,static_cast<int>(cy-ry)), bottom=std::min(dst->h,static_cast<int>(cy+ry)+1);
    for (int y=top;y<bottom;++y) {
        Uint32* row=reinterpret_cast<Uint32*>(static_cast<Uint8*>(dst->pixels)+y*dst->pitch);
        float dy=(y-cy)/ry;
        for (int x=left;x<right;++x) {
            float dx=(x-cx)/rx, d=dx*dx+dy*dy;
            if (d>=1.0f) continue;
            float falloff=1.0f-d;
            int alpha=static_cast<int>(255*strength*falloff*falloff);
            Uint32 raw=row[x];
            int r=((raw&f->Rmask)>>f->Rshift)<<f->Rloss;
            int g=((raw&f->Gmask)>>f->Gshift)<<f->Gloss;
            int b=((raw&f->Bmask)>>f->Bshift)<<f->Bloss;
            r=(255*alpha+r*(255-alpha))/255;
            g=(190*alpha+g*(255-alpha))/255;
            b=(65*alpha+b*(255-alpha))/255;
            row[x]=(raw&~masks)|((static_cast<Uint32>(r)>>f->Rloss)<<f->Rshift)|
                ((static_cast<Uint32>(g)>>f->Gloss)<<f->Gshift)|((static_cast<Uint32>(b)>>f->Bloss)<<f->Bshift);
        }
    }
    SDL_UnlockSurface(dst);
}
void draw_return_icon(SDL_Surface* dst, int cx, int cy, int radius, Uint32 color) {
    constexpr double pi=3.14159265358979323846;
    for (int degree=-145; degree<=105; ++degree) {
        double angle=degree*pi/180.0;
        int px=cx+static_cast<int>(std::lround(radius*std::cos(angle)));
        int py=cy+static_cast<int>(std::lround(radius*std::sin(angle)));
        fill(dst,px-2,py-2,5,5,color);
    }
    double angle=-145*pi/180.0;
    int ax=cx+static_cast<int>(std::lround(radius*std::cos(angle)));
    int ay=cy+static_cast<int>(std::lround(radius*std::sin(angle)));
    for (int dx=0;dx<15;++dx) {
        int half=dx*9/14;
        fill(dst,ax-5+dx,ay-half,1,half*2+1,color);
    }
}
void translucent_fill(SDL_Surface* dst, int x, int y, int w, int h, SDL_Color color) {
    surface_unique_ptr overlay(SDL_CreateRGBSurface(SDL_SWSURFACE, w, h, 32, 0x00ff0000, 0x0000ff00, 0x000000ff, 0));
    if (!overlay) return;
    const Uint32 transparent = SDL_MapRGB(overlay->format, 1, 2, 3);
    SDL_FillRect(overlay.get(), nullptr, transparent);
    const Uint32 ink = SDL_MapRGB(overlay->format, color.r, color.g, color.b);
    int radius = std::min({14, w/2, h/2});
    for (int row=0; row<h; ++row) {
        int dy = row < radius ? radius-row-1 : (row >= h-radius ? row-(h-radius) : 0);
        int inset = dy ? radius-static_cast<int>(std::sqrt(radius*radius-dy*dy)) : 0;
        SDL_Rect stripe{static_cast<Sint16>(inset), static_cast<Sint16>(row), static_cast<Uint16>(w-2*inset), 1};
        SDL_FillRect(overlay.get(), &stripe, ink);
    }
    SDL_SetColorKey(overlay.get(), SDL_SRCCOLORKEY, transparent);
    SDL_SetAlpha(overlay.get(), SDL_SRCALPHA, 100);
    SDL_Rect pos{static_cast<Sint16>(x),static_cast<Sint16>(y),0,0};
    SDL_BlitSurface(overlay.get(), nullptr, dst, &pos);
}
void label(SDL_Surface* dst, TTF_Font* font, const std::string& text, SDL_Color color, int x,int y,int maxwidth) {
    surface_unique_ptr img(TTF_RenderUTF8_Blended(font,text.c_str(),color)); if (!img) return;
    SDL_Rect old; SDL_GetClipRect(dst,&old); SDL_Rect clip{static_cast<Sint16>(x),static_cast<Sint16>(y),static_cast<Uint16>(maxwidth),static_cast<Uint16>(img->h)}; SDL_SetClipRect(dst,&clip);
    SDL_Rect pos{static_cast<Sint16>(x),static_cast<Sint16>(y),0,0}; SDL_BlitSurface(img.get(),nullptr,dst,&pos); SDL_SetClipRect(dst,&old);
}
void draw_exit_heading(SDL_Surface* dst, TTF_Font* font, SDL_Color ink, int x, int y, int w) {
    constexpr int cell=32;
    const int text_x=x+24;
    constexpr int seal_padding=5;
    constexpr int seal_size=2*(cell+seal_padding);
    const int stamp_x=x+w-24-2*cell-seal_padding;
    const int stamp_y=y+36+TTF_FontHeight(font)/2-cell;
    const int text_width=stamp_x-seal_padding-text_x-16;
    const auto seal_background=SDL_MapRGB(dst->format,247,233,212);
    rounded_fill(dst,stamp_x-seal_padding,stamp_y-seal_padding,seal_size,seal_size,5,seal_background);
    auto* stamp_font=cached_load_font("resources/fonts/NotoSansCJKsc-Regular.otf",28,FontLoadErrorOpt::NoThrow);
    if (!stamp_font) stamp_font=font;
    const SDL_Color seal_ink{130,99,77,0};
    const char* letters[]={"磚","心","閱","讀"};
    for (int i=0;i<4;++i) {
        surface_unique_ptr glyph(TTF_RenderUTF8_Blended(stamp_font,letters[i],seal_ink));
        if (!glyph || glyph->format->BytesPerPixel!=4 || SDL_LockSurface(glyph.get())!=0) continue;
        int left=glyph->w, top=glyph->h, right=-1, bottom=-1;
        for (int gy=0;gy<glyph->h;++gy) {
            const auto* row=reinterpret_cast<const Uint32*>(
                static_cast<const Uint8*>(glyph->pixels)+gy*glyph->pitch);
            for (int gx=0;gx<glyph->w;++gx) {
                if ((row[gx]&glyph->format->Amask)==0) continue;
                left=std::min(left,gx);
                right=std::max(right,gx);
                top=std::min(top,gy);
                bottom=std::max(bottom,gy);
            }
        }
        SDL_UnlockSurface(glyph.get());
        if (right<left || bottom<top) continue;
        SDL_Rect source{static_cast<Sint16>(left),static_cast<Sint16>(top),
            static_cast<Uint16>(right-left+1),static_cast<Uint16>(bottom-top+1)};
        SDL_Rect position{
            static_cast<Sint16>(stamp_x+(i%2)*cell+(cell-source.w)/2),
            static_cast<Sint16>(stamp_y+(i/2)*cell+(cell-source.h)/2),0,0};
        SDL_BlitSurface(glyph.get(),&source,dst,&position);
    }
    label(dst,font,"不再阅读一下了吗？",ink,text_x,y+18,text_width);
    label(dst,font,"休息也是不错的选择 :)",ink,text_x,y+54,text_width);
}
std::vector<std::string> wrap_text(TTF_Font* font, const std::string& title, int width_limit) {
    std::vector<std::string> lines; std::string line;
    for (size_t i=0; i<title.size();) {
        unsigned char c=static_cast<unsigned char>(title[i]);
        size_t n = c<0x80 ? 1 : (c & 0xe0)==0xc0 ? 2 : (c & 0xf0)==0xe0 ? 3 : (c & 0xf8)==0xf0 ? 4 : 1;
        n=std::min(n,title.size()-i); std::string candidate=line+title.substr(i,n); int width=0;
        if (!line.empty() && TTF_SizeUTF8(font,candidate.c_str(),&width,nullptr)==0 && width>width_limit) {lines.push_back(line); line.clear();}
        line+=title.substr(i,n); i+=n;
    }
    if (!line.empty()) lines.push_back(line);
    return lines;
}
void centered_book_title(SDL_Surface* dst, TTF_Font* font, const std::string& title, int x, int y, int w, int h) {
    if (!font) return;
    auto lines=wrap_text(font,title,w-20);
    int lineheight=TTF_FontLineSkip(font)+4; int maxlines=std::max(1,(h-20)/lineheight);
    if (lines.size()>static_cast<size_t>(maxlines)) lines.resize(maxlines);
    int top=y+(h-static_cast<int>(lines.size())*lineheight)/2;
    SDL_Color ink{75,48,22,0};
    for (const auto& text:lines) {int tw=0; TTF_SizeUTF8(font,text.c_str(),&tw,nullptr); label(dst,font,text,ink,x+std::max(0,(w-tw)/2),top,w-10); top+=lineheight;}
}
bool smart_pro_s_layout() {
    return SCREEN_WIDTH==1280 && SCREEN_HEIGHT==720;
}
int shelf_cover_width(int cell_width, int cover_height) {
    const int available=cell_width-44;
    return smart_pro_s_layout() ? std::min(available,cover_height*3/4) : available;
}
void draw_cover_inner_shadow(SDL_Surface* dst,int x,int y,int w,int h) {
    if (w<=0 || h<=0) return;
    static surface_unique_ptr shadow;
    if (!shadow || shadow->w!=w || shadow->h!=h) {
        shadow.reset(SDL_CreateRGBSurface(SDL_SWSURFACE,w,h,32,
            0x00ff0000,0x0000ff00,0x000000ff,0xff000000));
        if (!shadow) return;
        if (SDL_LockSurface(shadow.get())!=0) {
            shadow.reset();
            return;
        }
        constexpr int falloff=18;
        constexpr int radius=10;
        for (int row=0;row<h;++row) {
            auto* pixels=reinterpret_cast<Uint32*>(
                static_cast<Uint8*>(shadow->pixels)+row*shadow->pitch);
            const float edge_y=std::min(row,h-1-row)+0.5f;
            for (int col=0;col<w;++col) {
                const float edge_x=std::min(col,w-1-col)+0.5f;
                float depth=std::min(edge_x,edge_y);
                if (edge_x<radius && edge_y<radius) {
                    const float dx=radius-edge_x, dy=radius-edge_y;
                    depth=radius-std::sqrt(dx*dx+dy*dy);
                }
                const float coverage=std::clamp(depth+0.5f,0.0f,1.0f);
                const float fade=1.0f-std::clamp(depth/falloff,0.0f,1.0f);
                const auto alpha=static_cast<Uint8>(140*coverage*fade*fade);
                pixels[col]=SDL_MapRGBA(shadow->format,117,105,95,alpha);
            }
        }
        SDL_UnlockSurface(shadow.get());
        SDL_SetAlpha(shadow.get(),SDL_SRCALPHA,255);
    }
    SDL_Rect position{static_cast<Sint16>(x),static_cast<Sint16>(y),0,0};
    SDL_BlitSurface(shadow.get(),nullptr,dst,&position);
}
void shade_exit_background(SDL_Surface* dst) {
    surface_unique_ptr shade(SDL_CreateRGBSurface(SDL_SWSURFACE,dst->w,dst->h,32,0,0,0,0));
    if (!shade) return;
    SDL_FillRect(shade.get(),nullptr,SDL_MapRGB(shade->format,48,48,48));
    SDL_SetAlpha(shade.get(),SDL_SRCALPHA,76);
    SDL_BlitSurface(shade.get(),nullptr,dst,nullptr);
}
void draw_bottom_bar(FSState* s,SDL_Surface* dst,TTF_Font* font,bool home) {
    auto rgb=[dst](int r,int g,int b){return SDL_MapRGB(dst->format,r,g,b);};
    SDL_Color muted{126,101,82,0};
    const int footer=44;
    TTF_Font* hint=cached_load_font("resources/fonts/system-full.ttf",16,FontLoadErrorOpt::NoThrow);
    TTF_Font* badge_font=cached_load_font("resources/fonts/system-full.ttf",14,FontLoadErrorOpt::NoThrow);
    if (!hint) hint=font;
    if (!badge_font) badge_font=hint;
    const int bar_x=10, bar_y=SCREEN_HEIGHT-footer+2, bar_w=SCREEN_WIDTH-20, bar_h=footer-4;
    rounded_fill(dst,bar_x,bar_y,bar_w,bar_h,14,rgb(239,227,215));
    struct HintItem { const char* badge; const char* text; int badge_width; };
    std::vector<HintItem> items=home ? std::vector<HintItem>{ {"", "选择",22}, {"A", "打开",22}, {"B", "退出",22} }
        : std::vector<HintItem>{ {"", "选择",22}, {"A", "打开",22}, {"B", "返回",22},
        {"X", "随机",22}, {"MENU", "阅读设置",48}, {"SELECT", "操作",58}, {"L/R", "分类",34} };
    for (auto& item:items) {
        const std::string_view key=item.badge;
        if (key!="SELECT" && key!="MENU") continue;
        int text_width=0;
        TTF_SizeUTF8(badge_font,item.badge,&text_width,nullptr);
        item.badge_width=std::max(item.badge_width+8,text_width+20);
    }
    int item_gap=9; const int badge_gap=5;
    int total=0;
    for (const auto& item:items) {int tw=0; TTF_SizeUTF8(hint,item.text,&tw,nullptr); total+=item.badge_width+badge_gap+tw+item_gap;}
    total-=item_gap;
    if (total>bar_w-170) {
        TTF_Font* smaller=cached_load_font("resources/fonts/system-full.ttf",14,FontLoadErrorOpt::NoThrow);
        if (smaller) hint=smaller;
        item_gap=3; total=0;
        for (const auto& item:items) {int tw=0; TTF_SizeUTF8(hint,item.text,&tw,nullptr); total+=item.badge_width+badge_gap+tw+item_gap;}
        total-=item_gap;
    }
    int hx=bar_x+(bar_w-total)/2;
    const int center_y=bar_y+bar_h/2;
    TTF_Font* status_font=cached_load_font("resources/fonts/system-full.ttf",18,FontLoadErrorOpt::NoThrow);
    if (!status_font) status_font=hint;
    label(dst,status_font,s->status_time,muted,bar_x+10,center_y-TTF_FontHeight(status_font)/2,70);
    int battery_text_w=0; TTF_SizeUTF8(status_font,s->status_battery.c_str(),&battery_text_w,nullptr);
    int battery_text_x=bar_x+bar_w-10-battery_text_w;
    label(dst,status_font,s->status_battery,muted,battery_text_x,center_y-TTF_FontHeight(status_font)/2,battery_text_w);
    int battery_x=battery_text_x-25, battery_y=center_y-8; Uint32 battery_ink=rgb(126,101,82);
    fill(dst,battery_x,battery_y,19,2,battery_ink); fill(dst,battery_x,battery_y+14,19,2,battery_ink);
    fill(dst,battery_x,battery_y,2,16,battery_ink); fill(dst,battery_x+17,battery_y,2,16,battery_ink);
    fill(dst,battery_x+19,battery_y+5,2,6,battery_ink);
    if (s->battery_percent>=0) fill(dst,battery_x+3,battery_y+3,(13*s->battery_percent)/100,10,battery_ink);
    for (const auto& item:items) {
        if (item.badge[0]=='\0') {
            Uint32 shape=rgb(126,101,82); int cx=hx+11;
            for (int d=0; d<5; ++d) {
                fill(dst,cx-d,center_y-10+d,2*d+1,1,shape);
                fill(dst,cx-d,center_y+10-d,2*d+1,1,shape);
                fill(dst,cx-10+d,center_y-d,1,2*d+1,shape);
                fill(dst,cx+10-d,center_y-d,1,2*d+1,shape);
            }
        } else {
            rounded_fill(dst,hx,center_y-9,item.badge_width,22,11,rgb(91,70,56));
            rounded_fill(dst,hx,center_y-11,item.badge_width,20,10,rgb(139,112,91));
            fill(dst,hx+item.badge_width/2-3,center_y-8,6,1,rgb(176,151,129));
            int bw=0; TTF_SizeUTF8(badge_font,item.badge,&bw,nullptr);
            SDL_Color badge_text{255,249,241,0};
            label(dst,badge_font,item.badge,badge_text,hx+(item.badge_width-bw)/2,center_y-TTF_FontHeight(badge_font)/2,item.badge_width);
        }
        int tw=0; TTF_SizeUTF8(hint,item.text,&tw,nullptr);
        label(dst,hint,item.text,muted,hx+item.badge_width+badge_gap,center_y-TTF_FontHeight(hint)/2,tw);
        hx+=item.badge_width+badge_gap+tw+item_gap;
    }
 }
 }
FileSelector::FileSelector(Path path,SystemStyling& styling,Path favorites_file,Path library_root,Path last_book):state(std::make_unique<FSState>(path,styling,std::move(favorites_file))) {
    Path initial=std::filesystem::absolute(path).lexically_normal();
    std::error_code ec;
    if (!std::filesystem::is_directory(initial,ec) && initial.has_parent_path()) initial=initial.parent_path();
    while (!std::filesystem::is_directory(initial,ec)) { if (!initial.has_parent_path() || initial==initial.root_path()) { initial=std::filesystem::current_path(); break; } initial=initial.parent_path(); }
    state->home_path=initial;
    if (!library_root.empty() && std::filesystem::is_directory(library_root,ec)) {
        state->home_path=std::filesystem::absolute(library_root).lexically_normal();
    } else {
        for (Path p=initial; !p.empty(); p=p.parent_path()) {
            if (p.filename()=="Books") {state->home_path=p; break;}
            if (p==p.root_path()) break;
        }
    }
    auto relative=initial.lexically_relative(state->home_path);
    if (relative.empty() || (relative != "." && *relative.begin()=="..")) initial=state->home_path;
    state->path=initial;
    state->last_book=std::move(last_book);
    refresh_folder_tabs(state.get()); sync_tab_to_path(state.get()); refresh(state.get()); update_status(state.get());
    for(size_t i=0;i<state->entries.size();i++) if(state->entries[i].name==path.filename().string()) { change_cursor(state.get(),i); break; }
}
FileSelector::~FileSelector() = default;
bool FileSelector::render(SDL_Surface* dst,bool force) {
    auto* s=state.get(); if (!s->dirty && !force) return false; s->dirty=false;
    auto fmt=dst->format;
    auto rgb=[fmt](int r,int g,int b){return SDL_MapRGB(fmt,r,g,b);};
    const Uint32 background=rgb(248,242,232);
    SDL_Color ink{71,53,42,0}, muted{126,101,82,0};
    fill(dst,0,0,SCREEN_WIDTH,SCREEN_HEIGHT,background);
    TTF_Font* font=cached_load_font("resources/fonts/system-full.ttf",22,FontLoadErrorOpt::NoThrow);
    TTF_Font* heading=cached_load_font("resources/fonts/system-full.ttf",30,FontLoadErrorOpt::NoThrow);
    if (!font) font=cached_load_font("resources/fonts/pix.ttf",22,FontLoadErrorOpt::NoThrow);
    if (!heading) heading=font;
    if (!font) return true;
    if (s->show_home) {
        const int margin=52, w=SCREEN_WIDTH-margin*2;
        static surface_unique_ptr home_logo(IMG_Load(SDL_getenv("BRICKREAD_CONFIG")
            ? "home-logo.png" : "/mnt/SDCARD/Apps/BrickReaderRotateTest/home-logo.png"));
        int title_x=margin;
        constexpr int header_center_y=39;
        constexpr int divider_y=68, divider_height=1;
        const int title_y=header_center_y-TTF_FontHeight(heading)/2;
        if (home_logo) {
            SDL_Rect pos{static_cast<Sint16>(margin),static_cast<Sint16>(header_center_y-home_logo->h/2),0,0};
            SDL_BlitSurface(home_logo.get(),nullptr,dst,&pos);
            title_x+=home_logo->w+8;
        }
        label(dst,heading,"BrickRead",ink,title_x,title_y,w-180);
        TTF_Font* credit_font=cached_load_font("resources/fonts/system-full.ttf",18,FontLoadErrorOpt::NoThrow);
        if (!credit_font) credit_font=font;
        int title_width=0; TTF_SizeUTF8(heading,"BrickRead",&title_width,nullptr);
        label(dst,credit_font,"by yangwu0411",muted,title_x+title_width+8,title_y+16,170);
        const char* version="V1.0";
        int version_width=0;
        TTF_SizeUTF8(font,version,&version_width,nullptr);
        label(dst,font,version,muted,SCREEN_WIDTH-margin-version_width,header_center_y-TTF_FontHeight(font)/2,version_width);
        constexpr int section_gap=30, continue_height=150;
        fill(dst,margin,divider_y,w,divider_height,rgb(218,203,185));
        std::string progress;
        if (s->home_status) { auto status=s->home_status(); s->last_book=status.first; progress=status.second; }
        std::error_code ec; bool has_book=!s->last_book.empty() && std::filesystem::is_regular_file(s->last_book,ec);
        const int y=divider_y+divider_height+section_gap;
        rounded_fill(dst,margin,y,w,continue_height,15,s->home_selection==0 ? rgb(238,214,177) : rgb(239,231,218));
        int cover_x=margin+20, cover_y=y+13, cover_w=82, cover_h=124;
        rounded_fill(dst,cover_x,cover_y,cover_w,cover_h,5,rgb(218,200,172));
        if (has_book) {
            if (!s->home_cover_loaded || s->home_cover_path!=s->last_book) {
                s->home_cover=load_cover(s->last_book,cover_w,cover_h); s->home_cover_path=s->last_book; s->home_cover_loaded=true;
            }
            if (s->home_cover) {auto* im=s->home_cover.get(); SDL_Rect pos{static_cast<Sint16>(cover_x+(cover_w-im->w)/2),static_cast<Sint16>(cover_y+(cover_h-im->h)/2),0,0}; SDL_BlitSurface(im,nullptr,dst,&pos);}
            else {TTF_Font* cover_font=cached_load_font("resources/fonts/system-full.ttf",16,FontLoadErrorOpt::NoThrow); if (!cover_font) cover_font=font; centered_book_title(dst,cover_font,s->last_book.stem().string(),cover_x+4,cover_y+8,cover_w-8,cover_h-16);}
        }
        int text_x=cover_x+cover_w+24, text_w=margin+w-text_x-24;
        label(dst,heading,"继续阅读",ink,text_x,y+16,text_w);
        std::string last=has_book ? s->last_book.stem().string() : "还没有阅读记录";
        label(dst,font,last,muted,text_x,y+58,text_w);
        int percentage=-1; try {if (!progress.empty()) percentage=std::stoi(progress);} catch (...) {}
        if (has_book && percentage>=0 && percentage<=100) {
            label(dst,font,"已读 " + std::to_string(percentage) + "%",muted,text_x,y+92,text_w);
            int bar_x=text_x+115, bar_w=std::max(0,text_w-115);
            rounded_fill(dst,bar_x,y+103,bar_w,6,3,rgb(218,202,183));
            if (percentage>0) rounded_fill(dst,bar_x,y+103,std::max(1,bar_w*percentage/100),6,3,rgb(191,133,65));
        } else if (has_book) label(dst,font,"打开后显示阅读进度",muted,text_x,y+92,text_w);
        int gap=20, cell=(w-gap)/2, row_y=y+continue_height+section_gap;
        const int card_height=smart_pro_s_layout() ? 104 : 116, row_step=card_height+16;
        const char* titles[]={"全部书籍","我的收藏","最近阅读","随机阅读"};
        for (int i=1;i<=4;++i) {
            int x=margin+((i-1)%2)*(cell+gap);
            int card_y=row_y+((i-1)/2)*row_step;
            rounded_fill(dst,x,card_y,cell,card_height,15,s->home_selection==i ? rgb(238,214,177) : rgb(239,231,218));
            const int content_shift=smart_pro_s_layout() ? -7 : 0;
            int cx=x+cell/2, cy=card_y+36+content_shift; Uint32 icon=rgb(126,101,82);
            Uint32 card=s->home_selection==i ? rgb(238,214,177) : rgb(239,231,218);
            auto stroke=[&](int x1,int y1,int x2,int y2) {
                int steps=std::max(std::abs(x2-x1),std::abs(y2-y1));
                if (!steps) {rounded_fill(dst,x1-1,y1-1,3,3,1,icon); return;}
                for (int t=0;t<=steps;++t) {
                    int px=x1+(x2-x1)*t/steps, py=y1+(y2-y1)*t/steps;
                    rounded_fill(dst,px-1,py-1,3,3,1,icon);
                }
            };
            if (i==1) {
                const int book_height[]={33,38,30};
                constexpr int book_width=11, spine_gap=3, outline=3;
                for (int j=0;j<3;++j) {
                    const int book_x=cx-19+j*(book_width+spine_gap);
                    const int book_y=cy+19-book_height[j];
                    rounded_fill(dst,book_x,book_y,book_width,book_height[j],3,icon);
                    rounded_fill(dst,book_x+outline,book_y+outline,
                        book_width-2*outline,book_height[j]-2*outline,1,card);
                    fill(dst,book_x+outline,cy+9,book_width-2*outline,2,icon);
                }
            } else if (i==2) {
                // Draw an outlined star rather than relying on a font glyph.
                constexpr double pi=3.14159265358979323846;
                int xs[10],ys[10];
                for (int p=0;p<10;++p) {
                    double angle=-pi/2+p*pi/5, radius=p%2 ? 9.0 : 20.0;
                    xs[p]=cx+static_cast<int>(std::lround(radius*std::cos(angle)));
                    ys[p]=cy+static_cast<int>(std::lround(radius*std::sin(angle)));
                }
                for (int p=0;p<10;++p) stroke(xs[p],ys[p],xs[(p+1)%10],ys[(p+1)%10]);
            } else if (i==3) {
                rounded_fill(dst,cx-19,cy-19,38,38,19,icon);
                rounded_fill(dst,cx-16,cy-16,32,32,16,card);
                stroke(cx,cy-10,cx,cy);
                stroke(cx,cy,cx+8,cy+4);
            } else {
                rounded_fill(dst,cx-19,cy-19,38,38,8,icon);
                rounded_fill(dst,cx-16,cy-16,32,32,6,card);
                for (int d : {-9,0,9})
                    rounded_fill(dst,cx+d-2,cy+d-2,5,5,2,icon);
            }
            const char* title_text=titles[i-1];
            int title_w=0; TTF_SizeUTF8(heading,title_text,&title_w,nullptr);
            label(dst,heading,title_text,ink,cx-title_w/2,card_y+(smart_pro_s_layout() ? 59 : 65)+content_shift,cell-40);
        }
        const int quote_gap=smart_pro_s_layout() ? 30 : 40;
        const int quote_y=row_y+row_step+card_height+quote_gap;
        label(dst,font,"每日不止一句",muted,margin,quote_y+10,w);
        int quote_prefix_width=0, quote_emphasis_width=0;
        TTF_SizeUTF8(font,"每日",&quote_prefix_width,nullptr);
        TTF_SizeUTF8(font,"不止",&quote_emphasis_width,nullptr);
        rounded_fill(dst,margin+quote_prefix_width,quote_y+42,quote_emphasis_width,2,1,rgb(191,133,65));
        static surface_unique_ptr wordmark([]() -> SDL_Surface* {
            if (auto* native = IMG_Load("home-wordmark.png")) return native;
            return IMG_Load("quote-wordmark.png");
        }());
        int quote_width=w;
        if (wordmark) {
            SDL_Rect position{static_cast<Sint16>(SCREEN_WIDTH-margin-wordmark->w),
                static_cast<Sint16>(SCREEN_HEIGHT-54-wordmark->h),0,0};
            SDL_BlitSurface(wordmark.get(),nullptr,dst,&position);
            quote_width-=wordmark->w+24;
        }
        int quote_line_y=quote_y+51;
        for (const auto& line : wrap_text(heading,s->daily_quote,quote_width)) {
            label(dst,heading,line,ink,margin,quote_line_y,quote_width);
            quote_line_y+=TTF_FontLineSkip(heading);
        }
        draw_bottom_bar(s,dst,font,true);
        if (s->exit_confirm) {
            shade_exit_background(dst);
            int dw=520,dh=246,dx=(SCREEN_WIDTH-dw)/2,dy=(SCREEN_HEIGHT-dh)/2;
            rounded_fill(dst,dx+5,dy+5,dw,dh,12,rgb(210,195,177));
            rounded_fill(dst,dx,dy,dw,dh,12,rgb(255,251,245));
            TTF_Font* message=cached_load_font("resources/fonts/system-full.ttf",26,FontLoadErrorOpt::NoThrow); if (!message) message=font;
            draw_exit_heading(dst,message,ink,dx,dy,dw);
            const char* options[]={"继续阅读","退出阅读器"};
            for(int i=0;i<2;++i){int yy=dy+126+i*52;if(s->exit_menu_index==i)rounded_fill(dst,dx+18,yy-3,dw-36,42,7,rgb(244,226,196));label(dst,font,options[i],ink,dx+35,yy,dw-70);}
        }
        return true;
    }
    const int columns=4, rows=2, header=62, footer=44, gap=18;
    int cellw=(SCREEN_WIDTH-gap*(columns+1))/columns, cellh=(SCREEN_HEIGHT-header-footer-gap*(rows+1))/rows;
    const int coverh=cellh-47, coverw=shelf_cover_width(cellw,coverh);
    size_t first=s->page*PAGE_SIZE, count=std::min(PAGE_SIZE,s->entries.size()-std::min(first,s->entries.size()));
    if (s->covers.size()!=count) {s->covers.clear(); for(size_t i=0;i<count;i++) { const auto& e=s->entries[first+i]; s->covers.push_back(e.is_dir ? surface_unique_ptr{} : load_cover(s->targets[first+i],coverw,coverh)); }}
    static surface_unique_ptr shelf_logo(IMG_Load(SDL_getenv("BRICKREAD_CONFIG")
            ? "home-logo.png" : "/mnt/SDCARD/Apps/BrickReaderRotateTest/home-logo.png"));
    int shelf_title_x=gap;
    if (shelf_logo) {
        SDL_Rect pos{static_cast<Sint16>(gap),static_cast<Sint16>(9+(TTF_FontHeight(heading)-shelf_logo->h)/2),0,0};
        SDL_BlitSurface(shelf_logo.get(),nullptr,dst,&pos);
        shelf_title_x+=shelf_logo->w+7;
    }
    label(dst,heading,"书架",ink,shelf_title_x,9,SCREEN_WIDTH-shelf_title_x-gap);
    SDL_Color accent{173,107,39,0};
    std::vector<std::string> tabs={"全部书籍","我的收藏","最近阅读"};
    for (const auto& tab:s->folder_tabs) tabs.push_back(tab.first);
    const int left=170, right=SCREEN_WIDTH-160, slot_width=std::max(80,(right-left)/3);
    constexpr size_t visible_tabs=3;
    const size_t tab_count=std::min(tabs.size(),visible_tabs);
    const size_t preferred_start=s->tab_index>0 ? s->tab_index-1 : 0;
    const size_t start=std::min(preferred_start,tabs.size()-tab_count);
    TTF_Font* nav_badge_font=cached_load_font("resources/fonts/system-full.ttf",14,FontLoadErrorOpt::NoThrow);
    if (!nav_badge_font) nav_badge_font=font;
    constexpr int nav_text_y=18;
    const int nav_center_y=nav_text_y+TTF_FontHeight(font)/2;
    auto nav_badge=[&](int x,const char* text) {
        const int cy=nav_center_y, width=22;
        rounded_fill(dst,x,cy-9,width,22,11,rgb(91,70,56));
        rounded_fill(dst,x,cy-11,width,20,10,rgb(139,112,91));
        fill(dst,x+width/2-3,cy-8,6,1,rgb(176,151,129));
        int text_width=0; TTF_SizeUTF8(nav_badge_font,text,&text_width,nullptr);
        SDL_Color badge_text{255,249,241,0};
        label(dst,nav_badge_font,text,badge_text,x+(width-text_width)/2,cy-TTF_FontHeight(nav_badge_font)/2,width);
    };
    constexpr int nav_badge_gap=14;
    const size_t tab_end=start+tab_count;
    for (size_t i=start; i<tab_end; ++i) {
        int x=left+static_cast<int>(i-start)*slot_width;
        int text_width=0; TTF_SizeUTF8(font,tabs[i].c_str(),&text_width,nullptr);
        int shown_width=std::min(text_width,slot_width-12);
        int text_x=x+(slot_width-shown_width)/2;
        label(dst,font,tabs[i],i==s->tab_index ? accent : muted,text_x,nav_text_y,shown_width);
        if (i==start) nav_badge(std::max(left-24,text_x-22-nav_badge_gap),"L");
        if (i+1==tab_end) nav_badge(std::min(right,text_x+shown_width+nav_badge_gap),"R");
        if (i==s->tab_index) fill(dst,text_x,header-7,shown_width,2,rgb(191,133,65));
    }
    size_t book_count=0; for (const auto& e:s->entries) if (!e.is_dir) ++book_count;
    std::string count_label="共 " + std::to_string(book_count) + " 本";
    int count_w=0; TTF_SizeUTF8(font,count_label.c_str(),&count_w,nullptr);
    label(dst,font,count_label,muted,SCREEN_WIDTH-gap-count_w,18,count_w);
    fill(dst,gap,header-4,SCREEN_WIDTH-gap*2,1,rgb(218,203,185));
    const Uint32 covers[]={rgb(240,219,174),rgb(223,223,200),rgb(236,214,199),rgb(235,219,182)};
    for(size_t i=0;i<count;i++) {
        int x=gap+int(i%columns)*(cellw+gap), y=header+gap+int(i/columns)*(cellh+gap);
        int bx=x+(cellw-coverw)/2;
        bool selected=first+i==s->cursor;
        auto& e=s->entries[first+i];
        if (selected) {
            rounded_fill(dst,bx-10,y-10,coverw+20,coverh+20,15,rgb(231,219,206));
            rounded_fill(dst,bx-8,y-8,coverw+16,coverh+16,13,rgb(139,112,91));
            rounded_fill(dst,bx-5,y-5,coverw+10,coverh+10,10,rgb(242,227,207));
        } else {
            fill(dst,bx+4,y+5,coverw,coverh,rgb(225,213,198));
        }
        if (s->covers[i]) {
            auto* im=s->covers[i].get(); fill(dst,bx,y,coverw,coverh,rgb(246,239,228));
            SDL_Rect pos{static_cast<Sint16>(x+(cellw-im->w)/2),static_cast<Sint16>(y+(coverh-im->h)/2),0,0}; SDL_BlitSurface(im,nullptr,dst,&pos);
        } else if (e.is_dir && e.name!="..") {
            fill(dst,bx,y,coverw,coverh,rgb(224,228,218));
            int fw=std::min(100,coverw-34), fh=std::min(68,coverh/3);
            int fx=bx+(coverw-fw)/2, fy=y+coverh*2/5-fh/2;
            rounded_fill(dst,fx+3,fy-12,fw*2/5,20,5,rgb(145,156,135));
            rounded_fill(dst,fx,fy,fw,fh,8,rgb(145,156,135));
            rounded_fill(dst,fx+4,fy+8,fw-8,fh-12,6,rgb(174,184,161));
            centered_book_title(dst,font,e.name,bx+10,y+coverh*3/5,coverw-20,coverh/4);
        } else {
            fill(dst,bx,y,coverw,coverh,covers[(first+i)%4]);
            fill(dst,bx+7,y+3,2,coverh-6,rgb(193,170,135));
            fill(dst,bx+20,y+coverh/4,coverw-40,1,rgb(193,170,135));
            fill(dst,bx+20,y+coverh*3/4,coverw-40,1,rgb(193,170,135));
            std::string title=e.is_dir ? (e.name==".." ? "返回上级" : e.name) : Path(e.name).stem().string();
            if (e.is_dir && e.name=="..") {
                int radius=std::max(12,std::min(26,coverw/6));
                draw_return_icon(dst,bx+coverw/2,y+coverh*2/5,radius,rgb(126,91,58));
                centered_book_title(dst,font,title,bx+12,y+coverh*3/5,coverw-24,coverh/4);
            } else {
                centered_book_title(dst,font,title,bx+12,y+coverh/4,coverw-24,coverh/2);
            }
        }
        if (selected) draw_cover_inner_shadow(dst,bx-5,y-5,coverw+10,coverh+10);
        std::string name=e.is_dir ? (e.name==".." ? "返回上级" : e.name) : Path(e.name).stem().string();
        if (!e.is_dir && std::find(s->favorites.begin(),s->favorites.end(),s->targets[first+i])!=s->favorites.end()) name="★ " + name;
        int name_w=0; TTF_SizeUTF8(font,name.c_str(),&name_w,nullptr);
        int name_x=x+std::max(4,(cellw-std::min(name_w,cellw-8))/2);
        label(dst,font,name,ink,name_x,y+coverh+10,cellw-8);
        if (s->recent_tab) {
            auto path=s->targets[first+i].string();
            auto it=std::find_if(s->recent_books.begin(),s->recent_books.end(),[&](const auto& book){return book.first==path;});
            if (it!=s->recent_books.end() && !it->second.empty()) {
                std::string percent=it->second+"%";
                TTF_Font* small=cached_load_font("resources/fonts/system-full.ttf",16,FontLoadErrorOpt::NoThrow); if (!small) small=font;
                int pw=0; TTF_SizeUTF8(small,percent.c_str(),&pw,nullptr);
                int track_w=coverw-48, track_x=bx+10, track_y=y+coverh-16;
                rounded_fill(dst,bx+4,track_y-10,coverw-8,23,5,rgb(248,242,232));
                rounded_fill(dst,track_x,track_y,track_w,5,2,rgb(218,203,185));
                try {int value=std::max(0,std::min(100,std::stoi(it->second))); if (value) rounded_fill(dst,track_x,track_y,std::max(1,track_w*value/100),5,2,rgb(191,133,65));} catch (...) {}
                label(dst,small,percent,muted,bx+coverw-pw-6,track_y-8,pw);
            }
        }
    }
    if ((s->random_phase==1 || s->random_phase==2) && !s->random_display_books.empty()) {
        uint32_t elapsed=SDL_GetTicks()-s->random_started;
        Path shown=s->random_phase==2 ? s->random_target_path : s->random_display_books[(elapsed/75)%s->random_display_books.size()];
        const int box_w=std::min(420,static_cast<int>(SCREEN_WIDTH)-80), box_h=std::min(500,static_cast<int>(SCREEN_HEIGHT)-100);
        const int bx=(SCREEN_WIDTH-box_w)/2, by=(SCREEN_HEIGHT-box_h)/2;
        const int cover_w=std::min(235,box_w-48), cover_h=std::min(330,box_h-110);
        auto cache_key=shown.string();
        auto cover_it=s->random_cover_cache.find(cache_key);
        if (cover_it==s->random_cover_cache.end()) cover_it=s->random_cover_cache.emplace(cache_key,load_cover(shown,cover_w,cover_h)).first;
        SDL_Surface* selected_cover=cover_it->second.get();
        surface_unique_ptr shade{SDL_CreateRGBSurface(SDL_SWSURFACE,SCREEN_WIDTH,SCREEN_HEIGHT,32,0,0,0,0)};
        if (shade) {SDL_FillRect(shade.get(),nullptr,SDL_MapRGB(shade->format,31,24,20));SDL_SetAlpha(shade.get(),SDL_SRCALPHA,100);SDL_BlitSurface(shade.get(),nullptr,dst,nullptr);}
        int cx=bx+(box_w-cover_w)/2, cy=by+48;
        draw_book_glow(dst,cx+cover_w/2,cy+cover_h/2,cover_w,cover_h,elapsed);
        if (s->random_phase==2) {
            const char* heading_text="选中了！";
            int hw=0; TTF_SizeUTF8(heading,heading_text,&hw,nullptr);
            label(dst,heading,heading_text,ink,bx+(box_w-hw)/2,by+18,box_w-40);
        }
        int pulse=static_cast<int>((elapsed/120)%3);
        rounded_fill(dst,cx-5,cy-5,cover_w+10,cover_h+10,8,rgb(225,176,77));
        auto sparkle=[&](int sx,int sy,int size) {
            Uint32 gold=rgb(213,156,52);
            fill(dst,sx-size,sy-1,size*2+1,3,gold); fill(dst,sx-1,sy-size,3,size*2+1,gold);
            fill(dst,sx-2,sy-2,5,5,rgb(255,237,166));
        };
        sparkle(bx+54,cy+55,6+pulse); sparkle(bx+box_w-53,cy+112,8-pulse);
        sparkle(bx+63,cy+cover_h-50,7-pulse); sparkle(bx+box_w-57,cy+cover_h-33,5+pulse);
        rounded_fill(dst,cx+4,cy+4,cover_w,cover_h,6,rgb(218,203,185));
        rounded_fill(dst,cx,cy,cover_w,cover_h,6,rgb(240,219,174));
        if (selected_cover) {
            auto* im=selected_cover; SDL_Rect pos{static_cast<Sint16>(cx+(cover_w-im->w)/2),static_cast<Sint16>(cy+(cover_h-im->h)/2),0,0};
            SDL_BlitSurface(im,nullptr,dst,&pos);
        } else centered_book_title(dst,font,shown.stem().string(),cx+10,cy+10,cover_w-20,cover_h-20);
        std::string name=shown.stem().string(); int nw=0; TTF_SizeUTF8(font,name.c_str(),&nw,nullptr);
        label(dst,font,name,muted,bx+std::max(20,(box_w-std::min(nw,box_w-40))/2),cy+cover_h+18,box_w-40);
        TTF_Font* note=cached_load_font("resources/fonts/system-full.ttf",16,FontLoadErrorOpt::NoThrow); if(!note) note=font;
        label(dst,note,"B 取消",muted,bx+box_w-78,by+box_h-29,66);
    }
    draw_bottom_bar(s,dst,font,false);
    TTF_Font* hint=cached_load_font("resources/fonts/system-full.ttf",16,FontLoadErrorOpt::NoThrow);
    if (!hint) hint=font;
    if (s->favorites_tab && s->entries.empty()) label(dst,font,"还没有收藏，回到全部后选书并按 Select",muted,gap*2,header+gap*2,SCREEN_WIDTH-gap*4);
    if (s->favorite_menu && !s->entries.empty()) {
        shade_exit_background(dst);
        bool folder=s->entries[s->cursor].is_dir;
        bool marked=!folder && std::find(s->favorites.begin(),s->favorites.end(),s->targets[s->cursor])!=s->favorites.end();
        const int w=440, h=s->delete_confirm ? (folder ? 244 : 210) : 234;
        const int x=(SCREEN_WIDTH-w)/2, y=(SCREEN_HEIGHT-h)/2;
        rounded_fill(dst,x+5,y+5,w,h,12,rgb(210,195,177));
        rounded_fill(dst,x,y,w,h,12,rgb(255,251,245));
        if (s->delete_confirm) {
            label(dst,font,folder ? "确定删除这个文件夹？" : "确定删除这本书？",ink,x+24,y+18,w-48);
            label(dst,hint,folder ? s->entries[s->cursor].name : Path(s->entries[s->cursor].name).stem().string(),muted,x+24,y+52,w-48);
            if (folder) label(dst,hint,"其中的全部文件和子文件夹也会删除",ink,x+24,y+78,w-48);
            const char* labels[]={"确认删除", "取消"};
            for (int i=0;i<2;++i) {
                int yy=y+(folder ? 126 : 92)+i*46;
                if (s->favorite_menu_index==i) rounded_fill(dst,x+18,yy-3,w-36,38,7,rgb(244,226,196));
                label(dst,font,labels[i],ink,x+35,yy,w-70);
            }
            if (s->delete_failed) label(dst,hint,"删除失败，请检查存储卡",ink,x+20,y+h-20,w-40);
        } else {
            std::string action=marked ? "移出我的收藏" : "加入我的收藏";
            const std::string book_labels[]={action,"删除书籍","取消"};
            const std::string folder_labels[]={"删除文件夹","取消"};
            int count=folder ? 2 : 3;
            for (int i=0;i<count;++i) {
                int yy=y+22+i*52;
                if (s->favorite_menu_index==i) rounded_fill(dst,x+18,yy-3,w-36,42,7,rgb(244,226,196));
                label(dst,font,folder ? folder_labels[i] : book_labels[i],ink,x+35,yy,w-70);
            }
            if (s->favorite_save_failed) {
                label(dst,hint,"保存失败，请检查存储卡",ink,x+20,y+h-20,w-40);
            } else {
                static surface_unique_ptr menu_wordmark([]() -> SDL_Surface* {
                    if (auto* native = IMG_Load("settings-wordmark.png")) return native;
                    return IMG_Load("quote-wordmark.png");
                }());
                if (menu_wordmark) {
                    const int center_y=y+h-34;
                    const int wordmark_x=x+w-18-menu_wordmark->w;
                    SDL_Rect wordmark_pos{static_cast<Sint16>(wordmark_x),
                        static_cast<Sint16>(center_y-menu_wordmark->h/2),0,0};
                    SDL_BlitSurface(menu_wordmark.get(),nullptr,dst,&wordmark_pos);
                }
            }
        }
    }
    if (s->exit_confirm) {
        shade_exit_background(dst);
        int w=520,h=246,x=(SCREEN_WIDTH-w)/2,y=(SCREEN_HEIGHT-h)/2;
        rounded_fill(dst,x+5,y+5,w,h,12,rgb(210,195,177));
        rounded_fill(dst,x,y,w,h,12,rgb(255,251,245));
        TTF_Font* message_font=cached_load_font("resources/fonts/system-full.ttf",26,FontLoadErrorOpt::NoThrow);
        if (!message_font) message_font=font;
        draw_exit_heading(dst,message_font,ink,x,y,w);
        const char* labels[]={"继续阅读", "退出阅读器"};
        for (int i=0;i<2;++i) {
            int yy=y+126+i*52;
            if (s->exit_menu_index==i) rounded_fill(dst,x+18,yy-3,w-36,42,7,rgb(244,226,196));
            label(dst,font,labels[i],ink,x+35,yy,w-70);
        }
    }
    if (s->random_phase==1 || s->random_phase==2) draw_rainbow_marquee(dst,SDL_GetTicks()-s->random_started);
    return true;
}
bool FileSelector::is_done(){return state->done;}
bool FileSelector::is_home_screen() const {return state->show_home;}
bool FileSelector::is_randomizing() const {return state->random_phase!=0;}
SDL_Surface* FileSelector::copy_selected_cover(SDL_Surface* screen) const {
    if (!screen) return nullptr;
    SDL_Rect src{};
    if (state->show_home) {
        src={72,138,82,124};
    } else {
        if (state->entries.empty() || state->entries[state->cursor].is_dir) return nullptr;
        constexpr int columns=4, rows=2, header=62, footer=44, gap=18;
        int cellw=(SCREEN_WIDTH-gap*(columns+1))/columns, cellh=(SCREEN_HEIGHT-header-footer-gap*(rows+1))/rows;
        const int coverh=cellh-47, coverw=shelf_cover_width(cellw,coverh); size_t local=state->cursor-state->page*PAGE_SIZE;
        if (local>=PAGE_SIZE || coverw<=0 || coverh<=0) return nullptr;
        int x=gap+static_cast<int>(local%columns)*(cellw+gap), y=header+gap+static_cast<int>(local/columns)*(cellh+gap);
        src={static_cast<Sint16>(x+(cellw-coverw)/2),static_cast<Sint16>(y),static_cast<Uint16>(coverw),static_cast<Uint16>(coverh)};
    }
    SDL_Surface* copy=SDL_CreateRGBSurface(SDL_SWSURFACE,src.w,src.h,32,screen->format->Rmask,screen->format->Gmask,screen->format->Bmask,screen->format->Amask);
    if (!copy) return nullptr;
    if (SDL_BlitSurface(screen,&src,copy,nullptr)!=0) {SDL_FreeSurface(copy); return nullptr;}
    return copy;
}
bool FileSelector::on_tick(uint32_t now_ms) {
    auto* s=state.get(); bool changed=false;
    if (s->recent_tab && !s->random_phase && s->recent_provider && s->recent_provider()!=s->recent_books) {
        Path selected=s->entries.empty() ? Path{} : s->targets[s->cursor];
        refresh(s);
        auto it=std::find(s->targets.begin(),s->targets.end(),selected);
        if (it!=s->targets.end()) change_cursor(s,static_cast<size_t>(it-s->targets.begin()));
        changed=true;
    }
    if (s->random_phase==1) {
        if (now_ms-s->random_started>=2200) {
            s->favorites_tab=false; s->path=s->random_target_path.parent_path();
            sync_tab_to_path(s); refresh(s);
            auto it=std::find(s->targets.begin(),s->targets.end(),s->random_target_path);
            if (it==s->targets.end()) {s->random_phase=0; return true;}
            change_cursor(s,static_cast<size_t>(it-s->targets.begin()));
            s->random_phase=2; s->random_last_step=now_ms; changed=true;
        } else if (now_ms-s->random_last_step>=40) {
            s->dirty=true; s->random_last_step=now_ms; changed=true;
        }
    } else if (s->random_phase==2 && now_ms-s->random_last_step>=600) {
        s->random_phase=3; s->random_last_step=now_ms; s->dirty=true; changed=true;
    } else if (s->random_phase==3 && now_ms-s->random_last_step>=100) {
        s->random_phase=0; select_entry(s); changed=true;
    }
    if (now_ms-s->status_last_check>=1000) {s->status_last_check=now_ms; changed=update_status(s)||changed;}
    return changed;
}
void FileSelector::on_keypress(SDLKey key) {
    auto* s=state.get();
    if (s->random_phase) {
        if (key==SW_BTN_B) {
            s->random_phase=0; s->show_home=s->random_original_home; s->path=s->random_original_path; sync_tab_to_path(s);
            if (s->random_original_favorites) {s->favorites_tab=true; s->tab_index=1;}
            if (s->random_original_recent) {s->recent_tab=true; s->tab_index=2;}
            refresh(s); change_cursor(s,s->random_original); s->dirty=true;
        }
        return;
    }
    if (s->exit_confirm) {
        if (key==SW_BTN_B) {s->exit_confirm=false; s->dirty=true; return;}
        if (key==SW_BTN_UP || key==SW_BTN_DOWN) {s->exit_menu_index=1-s->exit_menu_index; s->dirty=true; return;}
        if (key==SW_BTN_A) {if (s->exit_menu_index==1) s->done=true; else s->exit_confirm=false; s->dirty=true; return;}
        return;
    }
    if (s->show_home) {
        if (key==SW_BTN_B) {s->exit_confirm=true; s->exit_menu_index=0; s->dirty=true; return;}
        int& choice=s->home_selection;
        if (key==SW_BTN_UP && choice>0) choice=choice<=2 ? 0 : choice-2;
        else if (key==SW_BTN_DOWN && choice<3) choice=choice==0 ? 1 : choice+2;
        else if (key==SW_BTN_LEFT && (choice==2 || choice==4)) --choice;
        else if (key==SW_BTN_RIGHT && (choice==1 || choice==3)) ++choice;
        else if (key==SW_BTN_A) {
            if (choice==0) {
                std::error_code ec;
                if (!s->last_book.empty() && std::filesystem::is_regular_file(s->last_book,ec) && s->selected)
                    s->selected(s->last_book);
            } else if (choice==4) {
                start_random_reading(s);
            } else {
                s->show_home=false;
                s->favorites_tab=choice==2;
                s->recent_tab=choice==3;
                s->tab_index=static_cast<size_t>(choice-1);
                s->path=s->home_path;
                refresh(s);
            }
        }
        s->dirty=true; return;
    }
    if (s->favorite_menu) {
        if (key==SW_BTN_B || key==SW_BTN_SELECT) {
            if (s->delete_confirm) {s->delete_confirm=false; s->delete_failed=false; s->favorite_menu_index=s->entries[s->cursor].is_dir ? 0 : 1;}
            else s->favorite_menu=false;
            s->dirty=true; return;
        }
        if (key==SW_BTN_UP || key==SW_BTN_DOWN) {
            int total=s->delete_confirm || s->entries[s->cursor].is_dir ? 2 : 3;
            s->favorite_menu_index=(s->favorite_menu_index + (key==SW_BTN_UP ? total-1 : 1))%total;
            s->dirty=true; return;
        }
        if (key==SW_BTN_A) {
            if (s->delete_confirm) {
                if (s->favorite_menu_index==0) {
                    bool success=s->entries[s->cursor].is_dir ? delete_selected_folder(s) : delete_selected_book(s);
                    if (!success) {s->delete_failed=true; s->dirty=true;}
                } else {s->delete_confirm=false; s->favorite_menu_index=s->entries[s->cursor].is_dir ? 0 : 1; s->dirty=true;}
            } else if (s->entries[s->cursor].is_dir) {
                if (s->favorite_menu_index==0) {s->delete_confirm=true; s->delete_failed=false; s->favorite_menu_index=1; s->dirty=true;}
                else {s->favorite_menu=false; s->dirty=true;}
            } else if (s->favorite_menu_index==0) {
                toggle_favorite(s); if (!s->favorite_save_failed) s->favorite_menu=false; s->dirty=true;
            } else if (s->favorite_menu_index==1) {
                s->delete_confirm=true; s->delete_failed=false; s->favorite_menu_index=1; s->dirty=true;
            } else {s->favorite_menu=false; s->dirty=true;}
            return;
        }
        return;
    }
    if (key==SW_BTN_L1) {switch_tab(s,-1); return;}
    if (key==SW_BTN_R1) {switch_tab(s,1); return;}
    if (key==SW_BTN_B) {
        if (s->favorites_tab || s->recent_tab) {
            s->favorites_tab=false; s->recent_tab=false; s->tab_index=0; s->path=s->home_path; refresh(s);
        } else if (s->path != s->home_path) {
            return_to_parent(s);
        } else {
            s->show_home=true; s->home_selection=1; s->dirty=true;
        }
        return;
    }
    if (key==SW_BTN_A) {select_entry(s); return;}
    if (key==SW_BTN_SELECT) {if (!s->entries.empty() && s->entries[s->cursor].name!="..") {s->favorite_menu=true; s->favorite_menu_index=0; s->favorite_save_failed=false; s->dirty=true;} return;}
    if (key==SW_BTN_X) {start_random_reading(s); return;}
    if(s->entries.empty()) return;
    size_t i=s->cursor;
    switch(key) {case SW_BTN_LEFT: if(i>0) change_cursor(s,i-1); break; case SW_BTN_RIGHT: change_cursor(s,i+1); break; case SW_BTN_UP: if(i>=4) change_cursor(s,i-4); break; case SW_BTN_DOWN: change_cursor(s,i+4); break; default: break;}
}
void FileSelector::on_keyheld(SDLKey key,uint32_t held) {if (!state->random_phase && !state->favorite_menu && !state->exit_confirm && (key==SW_BTN_UP || key==SW_BTN_DOWN || key==SW_BTN_LEFT || key==SW_BTN_RIGHT) && state->throttle(held)) on_keypress(key);}
void FileSelector::set_home_status_provider(std::function<std::pair<std::string,std::string>()> provider){state->home_status=std::move(provider);}
void FileSelector::set_recent_provider(std::function<std::vector<std::pair<std::string,std::string>>()> provider){state->recent_provider=std::move(provider);}
void FileSelector::set_on_file_selected(std::function<void(const Path&)> cb){state->selected=std::move(cb);}
void FileSelector::set_on_file_focus(std::function<void(const Path&)> cb){state->focus=std::move(cb);}
