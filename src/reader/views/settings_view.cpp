#include "./settings_view.h"
#include "./reader_view.h"
#include "./token_view/token_view_styling.h"

#include "reader/color_theme_def.h"
#include "reader/draw_modal_border.h"
#include "reader/font_catalog.h"
#include "reader/settings_store.h"
#include "reader/shoulder_keymap.h"
#include "reader/system_styling.h"
#include "reader/state_store.h"
#include "sys/keymap.h"
#include "sys/screen.h"
#include "util/sdl_font_cache.h"
#include "util/sdl_utils.h"

#include "extern/rotozoom/SDL_rotozoom.h"
#include <SDL/SDL_image.h>

#include <filesystem>
#include <algorithm>
#include <cmath>
#include <vector>

namespace {
std::string font_display_name(const std::string& path)
{
    const auto name = std::filesystem::path(path).stem().string();
    if (name == "pix") return "像素体";
    if (name == "LXGWWenKai-Regular") return "文楷";
    if (name == "NotoSansCJKsc-Regular") return "黑体";
    if (name == "NotoSerifCJKsc-Regular") return "宋体";
    if (name == "system-full") return "系统完整字体";
    if (name == "DejaVuSansMono") return "英文等宽";
    if (name == "DejaVuSans") return "英文无衬线";
    if (name == "DejaVuSerif") return "英文衬线";
    return name;
}

const char *theme_display_name(const std::string &name)
{
    if (name == "night_contrast") return "深色";
    if (name == "light_contrast") return "明亮";
    if (name == "light_sepia") return "护眼";
    if (name == "vampire") return "暗红";
    return name.c_str();
}
}

SettingsView::SettingsView(
    SystemStyling &sys_styling,
    TokenViewStyling &token_view_styling,
    StateStore &state_store,
    std::string font_name
) : font_name(font_name),
    sys_styling(sys_styling),
    token_view_styling(token_view_styling),
    state_store(state_store),
    styling_sub_id(sys_styling.subscribe_to_changes([this](SystemStyling::ChangeId) {
        needs_render = true;
    }))
{
}

SettingsView::~SettingsView()
{
    sys_styling.unsubscribe_from_changes(styling_sub_id);
}

bool SettingsView::render(SDL_Surface *dst, bool force_render)
{
    if (!needs_render && !force_render) return false;
    needs_render=false;
    TTF_Font *body=cached_load_font("resources/fonts/system-full.ttf",23,FontLoadErrorOpt::NoThrow);
    TTF_Font *title=cached_load_font("resources/fonts/system-full.ttf",30,FontLoadErrorOpt::NoThrow);
    TTF_Font *small=cached_load_font("resources/fonts/system-full.ttf",18,FontLoadErrorOpt::NoThrow);
    if (!body) body=cached_load_font(font_name,23,FontLoadErrorOpt::NoThrow);
    if (!body) return false;
    if (!title) title=body;
    if (!small) small=body;
    auto rgb=[dst](int r,int g,int b){return SDL_MapRGB(dst->format,r,g,b);};
    auto rect=[dst](int x,int y,int w,int h,Uint32 color) {
        SDL_Rect r{static_cast<Sint16>(x),static_cast<Sint16>(y),static_cast<Uint16>(std::max(0,w)),static_cast<Uint16>(std::max(0,h))};
        SDL_FillRect(dst,&r,color);
    };
    auto round=[&](int x,int y,int w,int h,int radius,Uint32 color) {
        radius=std::min({radius,w/2,h/2});
        for (int row=0;row<h;++row) {
            int dy=row<radius ? radius-row-1 : (row>=h-radius ? row-(h-radius) : 0);
            int inset=dy ? radius-static_cast<int>(std::sqrt(radius*radius-dy*dy)) : 0;
            rect(x+inset,y+row,w-2*inset,1,color);
        }
    };
    auto text=[dst](TTF_Font *f,const std::string& str,SDL_Color color,int x,int y,int maxw) {
        surface_unique_ptr img{TTF_RenderUTF8_Blended(f,str.c_str(),color)};
        if (!img || maxw<=0) return;
        SDL_Rect old; SDL_GetClipRect(dst,&old);
        SDL_Rect clip{static_cast<Sint16>(x),static_cast<Sint16>(y),static_cast<Uint16>(maxw),static_cast<Uint16>(img->h)};
        SDL_SetClipRect(dst,&clip);
        SDL_Rect pos{static_cast<Sint16>(x),static_cast<Sint16>(y),0,0};
        SDL_BlitSurface(img.get(),nullptr,dst,&pos); SDL_SetClipRect(dst,&old);
    };
    surface_unique_ptr shade{SDL_CreateRGBSurface(SDL_SWSURFACE,SCREEN_WIDTH,SCREEN_HEIGHT,32,0,0,0,0)};
    if (shade) {
        SDL_FillRect(shade.get(),nullptr,SDL_MapRGB(shade->format,31,24,20));
        SDL_SetAlpha(shade.get(),SDL_SRCALPHA,105); SDL_BlitSurface(shade.get(),nullptr,dst,nullptr);
    }
    const auto reader = active_reader.lock();
    const int shortcut_row_height=reader ? 31 : 0;
    const int w=std::min(620,static_cast<int>(SCREEN_WIDTH)-48), h=547+shortcut_row_height;
    const int x=(SCREEN_WIDTH-w)/2, y=(SCREEN_HEIGHT-h)/2;
    round(x+5,y+5,w,h,16,rgb(210,195,177));
    round(x,y,w,h,16,rgb(251,246,238));
    SDL_Color ink{71,53,42,0}, muted{126,101,82,0}, accent{173,107,39,0};
    const int title_y=y+12;
    text(title,"阅读设置",ink,x+28,title_y,w-56);
    static surface_unique_ptr wordmark([]() -> SDL_Surface* {
        if (auto* native = IMG_Load("settings-wordmark.png")) return native;
        surface_unique_ptr source(IMG_Load("quote-wordmark.png"));
        return source ? zoomSurface(source.get(),0.76,0.76,SMOOTHING_ON) : nullptr;
    }());
    if (wordmark) {
        int lowest_glyph=0;
        for (const Uint16 glyph : {u'阅',u'读',u'设',u'置'}) {
            int glyph_bottom=0;
            if (TTF_GlyphMetrics(title,glyph,nullptr,nullptr,&glyph_bottom,nullptr,nullptr)==0)
                lowest_glyph=std::min(lowest_glyph,glyph_bottom);
        }
        const int title_bottom=title_y+TTF_FontAscent(title)-lowest_glyph;
        constexpr int wordmark_transparent_bottom=3;
        SDL_Rect position{static_cast<Sint16>(x+w-26-wordmark->w),
            static_cast<Sint16>(title_bottom-wordmark->h+wordmark_transparent_bottom),0,0};
        SDL_BlitSurface(wordmark.get(),nullptr,dst,&position);
    }
    rect(x+26,y+63,w-52,1,rgb(221,205,186));
    std::vector<std::pair<std::string,std::string>> rows={
        {"主题",theme_display_name(sys_styling.get_color_theme())},
        {"字号",std::to_string(sys_styling.get_font_size())},
        {"字体",font_display_name(sys_styling.get_font_name())},
        {"阅读进度",token_view_styling.get_progress_reporting()==ProgressReporting::CHAPTER_PERCENT ? "章节百分比" : "全书百分比"},
        {"行距",std::to_string(token_view_styling.get_line_spacing())},
        {"字距",std::to_string(token_view_styling.get_letter_spacing())},
        {"隐藏状态栏",token_view_styling.get_show_title_bar() ? "关" : "开"}
    };
    const bool auto_reading = reader ? reader->is_auto_scrolling() :
        state_store.get_setting("auto_read_on_open") == "1";
    const char* auto_reading_label = auto_reading ? "开" : "关";
    if (!reader && auto_reading) auto_reading_label = "开（打开书籍后自动滚动）";
    rows.emplace_back("自动阅读", auto_reading_label);
    const int row_h=51, value_x=x+std::max(170,w/3);
    for (size_t i=0;i<rows.size();++i) {
        int row_y=y+76+static_cast<int>(i)*row_h;
        bool selected=i==line_selected;
        if (selected) round(x+18,row_y-5,w-36,43,9,rgb(242,227,207));
        text(body,rows[i].first,selected ? ink : muted,x+34,row_y,w/3-35);
        if (selected) text(body,"<",accent,value_x,row_y,24);
        text(body,rows[i].second,selected ? ink : muted,value_x+26,row_y,x+w-65-(value_x+26));
        if (selected) text(body,">",accent,x+w-48,row_y,24);
    }
    rect(x+26,y+h-46-shortcut_row_height,w-52,1,rgb(221,205,186));
    const int hint_y = y+h-36-shortcut_row_height;
    const int hint_height = TTF_FontHeight(small);
    auto badge_base = [&](int bx, int by, int width) {
        round(bx,by+2,width,22,11,rgb(91,70,56));
        round(bx,by,width,20,10,rgb(139,112,91));
        rect(bx+width/2-3,by+3,6,1,rgb(176,151,129));
    };
    auto direction_badge = [&](int bx, bool vertical) {
        const int badge_y = hint_y+(hint_height-20)/2;
        badge_base(bx,badge_y,24);
        const Uint32 arrow = rgb(255,249,241);
        for (int step=0; step<4; ++step) {
            if (vertical) {
                rect(bx+11-step,badge_y+3+step,2+step*2,1,arrow);
                rect(bx+11-step,badge_y+16-step,2+step*2,1,arrow);
            } else {
                rect(bx+4+step,badge_y+9-step,1,2+step*2,arrow);
                rect(bx+19-step,badge_y+9-step,1,2+step*2,arrow);
            }
        }
    };
    auto hint_width = [&](const char* value) {
        int width=0;
        TTF_SizeUTF8(small,value,&width,nullptr);
        return width;
    };
    auto badge_width = [&](const char* key) {
        return std::max(24,hint_width(key)+10);
    };
    auto badge = [&](int& bx, int ty, const char* key) {
        const int key_width=hint_width(key);
        const int width=badge_width(key);
        badge_base(bx,ty+(hint_height-20)/2,width);
        text(small,key,SDL_Color{255,249,241,0},bx+(width-key_width)/2,ty,key_width);
        bx += width+5;
    };
    auto hint_text = [&](int& bx, int ty, const char* label, int gap) {
        int width = 0;
        TTF_SizeUTF8(small,label,&width,nullptr);
        text(small,label,muted,bx,ty,width);
        bx += width+gap;
    };
    auto rotation_hint = [&](int& pos, int line_y) {
        badge(pos,line_y,"L2");
        badge(pos,line_y,"R2");
        hint_text(pos,line_y,"旋转",0);
    };
    int up_down_x=x+30, left_right_x=x+162, return_x=x+294, rotate_x=0;
    if (reader) {
        const int first_width=31+hint_width("上下选择");
        const int second_width=31+hint_width("左右调整");
        const int return_width=badge_width("B")+badge_width("MENU")+10+hint_width("返回");
        const int rotate_width=badge_width("L2")+badge_width("R2")+10+hint_width("旋转");
        const int spare=std::max(0,w-60-first_width-second_width-return_width-rotate_width);
        left_right_x=up_down_x+first_width+spare/3;
        return_x=up_down_x+first_width+second_width+spare*2/3;
        rotate_x=return_x+return_width+spare-spare*2/3;
    }
    direction_badge(up_down_x,true);
    text(small,"上下选择",muted,up_down_x+31,hint_y,95);
    direction_badge(left_right_x,false);
    text(small,"左右调整",muted,left_right_x+31,hint_y,95);
    badge(return_x,hint_y,"B");
    badge(return_x,hint_y,"MENU");
    hint_text(return_x,hint_y,"返回",0);
    if (reader) rotation_hint(rotate_x,hint_y);

    if (!reader) return true;

    const int shortcut_y = y+h-36;
    const int shortcut_label_x = x+30;
    constexpr int shortcut_label_gap = 12;
    int shortcut_x = shortcut_label_x;
    hint_text(shortcut_x,shortcut_y,"阅读快捷键",shortcut_label_gap);
    rect(shortcut_label_x,shortcut_y+hint_height+1,
        shortcut_x-shortcut_label_x-shortcut_label_gap,1,rgb(139,112,91));
    badge(shortcut_x,shortcut_y,"A");
    hint_text(shortcut_x,shortcut_y,"切换状态栏",14);
    badge(shortcut_x,shortcut_y,"START");
    hint_text(shortcut_x,shortcut_y,"自动阅读",14);
    if (reader) {
        badge(shortcut_x,shortcut_y,"SELECT");
        hint_text(shortcut_x,shortcut_y,"目录",0);
    }
    return true;
}

bool SettingsView::is_done()
{
    return _is_done;
}

bool SettingsView::is_modal()
{
    return true;
}

void SettingsView::on_change_theme(int dir)
{
    std::string theme = sys_styling.get_color_theme();
    sys_styling.set_color_theme(
        (dir < 0) ?
            get_prev_theme(theme) :
            get_next_theme(theme)
    );
}

void SettingsView::on_change_font_size(int dir)
{
    sys_styling.set_font_size(
        (dir < 0) ?
            sys_styling.get_prev_font_size() :
            sys_styling.get_next_font_size()
    );
}

void SettingsView::on_change_font_name(int dir)
{
    std::string font_name = sys_styling.get_font_name();
    sys_styling.set_font_name(
        (dir < 0) ?
            get_prev_font_name(font_name) :
            get_next_font_name(font_name)
    );
}

void SettingsView::on_change_shoulder_keymap(int dir)
{
    const auto &keymap = sys_styling.get_shoulder_keymap();
    sys_styling.set_shoulder_keymap(
        (dir < 0) ?
            get_prev_shoulder_keymap(keymap) :
            get_next_shoulder_keymap(keymap)
    );
}

void SettingsView::on_change_progress()
{
    token_view_styling.set_progress_reporting(
        get_next_progress_reporting(token_view_styling.get_progress_reporting())
    );
}

void SettingsView::on_keypress(SDLKey key)
{
    switch (key) {
        case SW_BTN_UP:
            line_selected = (line_selected + num_menu_items - 1) % num_menu_items;
            needs_render = true;
            break;
        case SW_BTN_DOWN:
            line_selected = (line_selected + 1) % num_menu_items;
            needs_render = true;
            break;
        case SW_BTN_LEFT:
        case SW_BTN_RIGHT:
            {
                int dir = (key == SW_BTN_LEFT) ? -1 : 1;
                if (line_selected == 0)
                {
                    on_change_theme(dir);
                }
                else if (line_selected == 1)
                {
                    on_change_font_size(dir);
                }
                else if (line_selected == 2)
                {
                    on_change_font_name(dir);
                }
                else if (line_selected == 3)
                {
                    on_change_progress();
                }
                else if (line_selected == 4)
                {
                    token_view_styling.set_line_spacing(token_view_styling.get_line_spacing() + dir * 2);
                }
                else if (line_selected == 5)
                {
                    token_view_styling.set_letter_spacing(token_view_styling.get_letter_spacing() + dir);
                }
                else if (line_selected == 6)
                {
                    token_view_styling.set_show_title_bar(!token_view_styling.get_show_title_bar());
                }
                else if (line_selected == 7)
                {
                    if (auto reader = active_reader.lock())
                    {
                        reader->on_keypress(SW_BTN_START);
                    }
                    else
                    {
                        const bool enabled = state_store.get_setting("auto_read_on_open") == "1";
                        state_store.set_setting("auto_read_on_open", enabled ? "0" : "1");
                        state_store.flush();
                    }
                }
                needs_render = true;
            }
            break;
        case SW_BTN_B:
            {
                _is_done = true;
            }
            break;
        default:
            break;
    }
}

void SettingsView::terminate()
{
    _is_done = true;
}

void SettingsView::unterminate(const std::shared_ptr<ReaderView>& reader)
{
    active_reader = reader;
    needs_render = true;
    _is_done = false;
}
