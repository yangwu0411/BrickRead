#include "./token_view.h"

#include "./token_line_scroller.h"
#include "./token_view_styling.h"

#include "doc_api/doc_reader.h"
#include "reader/brick_layout.h"
#include "reader/system_styling.h"
#include "reader/shoulder_keymap.h"
#include "sys/keymap.h"
#include "sys/screen.h"
#include "util/sdl_utils.h"
#include "util/sdl_font_cache.h"
#include "util/throttled.h"

#include <algorithm>
#include <ctime>
#include <cstring>
#include <stdexcept>
#include <SDL/SDL_timer.h>
namespace {

size_t utf8_char_length(const char* s, size_t remaining) {
    unsigned char c = static_cast<unsigned char>(*s);
    size_t n = c < 0x80 ? 1 : (c & 0xe0) == 0xc0 ? 2 : (c & 0xf0) == 0xe0 ? 3 : (c & 0xf8) == 0xf0 ? 4 : 1;
    return std::min(n, remaining);
}
int spaced_width(TTF_Font* font, const char* text, size_t length, int spacing) {
    if (!spacing) { std::string tmp(text, length); int width=0; TTF_SizeUTF8(font,tmp.c_str(),&width,nullptr); return width; }
    int width=0; size_t count=0;
    for (size_t i=0; i<length;) {
        size_t n=utf8_char_length(text+i,length-i); std::string glyph(text+i,n); int w=0;
        if (TTF_SizeUTF8(font,glyph.c_str(),&w,nullptr) != 0) return 0;
        width+=w; if (count++) width+=spacing; i+=n;
    }
    return width;
}
bool line_fits_on_screen(TTF_Font *font, int avail_width, const char *s, uint32_t len, int spacing) {
    return spaced_width(font,s,len,spacing) <= avail_width;
}
surface_unique_ptr render_spaced_text(TTF_Font* font, const char* text, SDL_Color fg, SDL_Color bg, int spacing) {
    if (!spacing) return surface_unique_ptr(TTF_RenderUTF8_Shaded(font,text,fg,bg));
    size_t len=std::strlen(text); int width=spaced_width(font,text,len,spacing); int height=TTF_FontHeight(font);
    if (width <= 0 || height <= 0 || width > 32767) return {};
    surface_unique_ptr result(SDL_CreateRGBSurface(SDL_SWSURFACE,width,height,32,0x00ff0000,0x0000ff00,0x000000ff,0));
    if (!result) return {};
    SDL_FillRect(result.get(),nullptr,SDL_MapRGB(result->format,bg.r,bg.g,bg.b));
    int x=0;
    for (size_t i=0; i<len;) {
        size_t n=utf8_char_length(text+i,len-i); std::string glyph(text+i,n); int w=0;
        TTF_SizeUTF8(font,glyph.c_str(),&w,nullptr);
        surface_unique_ptr part(TTF_RenderUTF8_Shaded(font,glyph.c_str(),fg,bg));
        if (part) { SDL_Rect dst{static_cast<Sint16>(x),0,0,0}; SDL_BlitSurface(part.get(),nullptr,result.get(),&dst); }
        x+=w+spacing; i+=n;
    }
    return result;
}

}  // namespace

struct TokenViewState
{
    SystemStyling &sys_styling;
    TokenViewStyling &token_view_styling;
    const uint32_t sys_styling_sub_id;
    const uint32_t token_view_styling_sub_id;

    TTF_Font *current_font = nullptr;

    const int line_padding = 4;
    int line_height;
    int applied_line_spacing = 0;
    int applied_letter_spacing = 0;

    TokenLineScroller line_scroller;

    bool needs_render = true;
    bool auto_scroll = false;
    uint32_t auto_last_tick = 0;
    uint32_t auto_elapsed = 0;
    int auto_offset = 0;

    std::string title;
    int title_progress_percent = 0;
    uint32_t clock_last_check = 0;
    std::string clock_text;

    std::function<void(DocAddr)> on_scroll;

    Throttled line_scroll_throttle;
    Throttled page_scroll_throttle;

    int num_display_lines() const
    {
        return SCREEN_HEIGHT / line_height;
    }

    int num_text_display_lines() const
    {
        return num_display_lines();
    }

    int excess_pxl_y() const
    {
        return SCREEN_HEIGHT - num_display_lines() * line_height;
    }

    int line_pxl_limit_y() const
    {
        if (!token_view_styling.get_show_title_bar())
        {
            return SCREEN_HEIGHT;
        }

        auto *font = cached_load_font(sys_styling.get_font_name(), 18);
        return std::max(0, static_cast<int>(SCREEN_HEIGHT) - detect_line_height(font) - 8);
    }

    TokenViewState(std::shared_ptr<DocReader> reader, DocAddr address, SystemStyling &sys_styling, TokenViewStyling &token_view_styling)
        : sys_styling(sys_styling),
          token_view_styling(token_view_styling),
          sys_styling_sub_id(sys_styling.subscribe_to_changes([this](SystemStyling::ChangeId change_id) {
              if (change_id == SystemStyling::ChangeId::FONT_SIZE || change_id == SystemStyling::ChangeId::FONT_NAME)
              {
                  current_font = this->sys_styling.get_loaded_font();
                  line_height = detect_line_height(current_font) + line_padding + this->token_view_styling.get_line_spacing();
                  line_scroller.set_line_height_pixels(line_height);
                  line_scroller.reset_buffer();  // need to re-wrap lines if font-size changed
              }
              needs_render = true;
          })),
          token_view_styling_sub_id(token_view_styling.subscribe_to_changes([this]() {
              int ls = this->token_view_styling.get_line_spacing();
              int cs = this->token_view_styling.get_letter_spacing();
              if (ls != applied_line_spacing || cs != applied_letter_spacing) {
                  applied_line_spacing = ls; applied_letter_spacing = cs;
                  line_height = detect_line_height(current_font) + line_padding + ls;
                  line_scroller.set_line_height_pixels(line_height);
                  line_scroller.reset_buffer();
                  auto_offset = 0; auto_elapsed = 0;
              }
              needs_render = true;
          })),
          current_font(sys_styling.get_loaded_font()),
          line_height(detect_line_height(sys_styling.get_font_name(), sys_styling.get_font_size()) + line_padding + token_view_styling.get_line_spacing()),
          applied_line_spacing(token_view_styling.get_line_spacing()),
          applied_letter_spacing(token_view_styling.get_letter_spacing()),
          line_scroller(
              reader,
              address,
              [this](const char *s, uint32_t len) {
                  return line_fits_on_screen(
                      current_font,
                      SCREEN_WIDTH - line_padding * 2,
                      s,
                      len,
                      this->token_view_styling.get_letter_spacing()
                  );
              },
              line_height
          ),
          line_scroll_throttle(250, 50),
          page_scroll_throttle(750, 150)
    {
    }

    ~TokenViewState()
    {
        sys_styling.unsubscribe_from_changes(sys_styling_sub_id);
        token_view_styling.unsubscribe_from_changes(token_view_styling_sub_id);
    }
};

TokenView::TokenView(std::shared_ptr<DocReader> reader, DocAddr address, SystemStyling &sys_styling, TokenViewStyling &token_view_styling)
    : state(std::make_unique<TokenViewState>(reader, address, sys_styling, token_view_styling))
{
}

TokenView::~TokenView()
{
}

bool TokenView::render(SDL_Surface *dest_surface, bool force_render)
{
    if (!state->needs_render && !force_render)
    {
        return false;
    }
    state->needs_render = false;

    scroll(0);  // Will adjust scroll position if necessary for end of book

    TTF_Font *font = state->current_font;
    const auto &theme = state->sys_styling.get_loaded_color_theme();
    const int line_height = state->line_height;
    const int line_padding = state->line_padding;

    // Clear screen
    {
        SDL_Rect rect = {0, 0, SCREEN_WIDTH, SCREEN_HEIGHT};
        const auto &bgcolor = theme.background;

        SDL_FillRect(
            dest_surface,
            &rect,
            SDL_MapRGB(dest_surface->format, bgcolor.r, bgcolor.g, bgcolor.b)
        );
    }

    int num_text_display_lines = state->num_text_display_lines();
    const int padding_y = state->auto_scroll && !state->token_view_styling.get_show_title_bar()
        ? state->excess_pxl_y() : state->excess_pxl_y() / 2;
    int line_y = padding_y - state->auto_offset;
    const int body_limit = state->line_pxl_limit_y();
    const int render_lines = num_text_display_lines + (state->auto_offset > 0 ? 1 : 0);

    for (int i = 0; i < render_lines; ++i)
    {
        const DisplayLine *line = state->line_scroller.get_line_relative(i);
        if (line)
        {
            if (line->type == DisplayLine::Type::Text)
            {
                const auto *text_line = static_cast<const TextLine *>(line);
                const char *s = text_line->text.c_str();
                auto surface = render_spaced_text(font, s, theme.main_text, theme.background, state->token_view_styling.get_letter_spacing());
                if (surface)
                {
                    int top = line_y + line_padding / 2;
                    auto clip = brick_layout::clip_line(top, surface->h, body_limit);
                    if (clip.height > 0)
                    {
                        SDL_Rect source_rect = {0, static_cast<Sint16>(clip.source_y), static_cast<Uint16>(surface->w), static_cast<Uint16>(clip.height)};
                        SDL_Rect dest_rect = {
                            static_cast<Sint16>(line_padding + (text_line->centered ? (SCREEN_WIDTH - 2 * line_padding - surface->w) /2 : 0)),
                            static_cast<Sint16>(clip.destination_y), 0, 0
                        };
                        SDL_BlitSurface(surface.get(), &source_rect, dest_surface, &dest_rect);
                    }
                }
            }
            else if (line->type == DisplayLine::Type::Image || (line->type == DisplayLine::Type::ImageRef && i == 0))
            {
                const ImageLine *image_line = nullptr;
                uint32_t line_offset = 0;

                if (line->type == DisplayLine::Type::ImageRef)
                {
                    line_offset = static_cast<const ImageRefLine *>(line)->offset;
                    const DisplayLine *ref_line = state->line_scroller.get_line_relative(i - line_offset);
                    if (ref_line)
                    {
                        if (ref_line->type != DisplayLine::Type::Image)
                        {
                            throw std::runtime_error("ImageRefLine points to non image");
                        }
                        image_line = static_cast<const ImageLine *>(ref_line);
                    }
                }
                else
                {
                    image_line = static_cast<const ImageLine *>(line);
                }

                if (image_line)
                {
                    auto *surface = state->line_scroller.load_scaled_image(image_line->image_path);

                    // Amount of line height not used by image
                    uint32_t img_excess_y = image_line->num_lines * line_height - image_line->height;
                    // Y coordinate of image in screen space
                    int screen_start_y = line_y + img_excess_y / 2 - line_height * line_offset;

                    // Crop off-screen part of image. Allow to extend to edge of screen.
                    Sint16 src_y = std::max(-screen_start_y, 0);
                    Sint16 dst_y = std::max(screen_start_y, 0);

                    if (surface && src_y < (Sint16)image_line->height && dst_y < body_limit)
                    {
                        Uint16 width = image_line->width;
                        Uint16 height = image_line->height - src_y;

                        // Crop bottom
                        auto dst_y_bottom = dst_y + height;
                        Uint16 y_limit = state->line_pxl_limit_y();
                        if (dst_y_bottom > y_limit)
                        {
                            height -= dst_y_bottom - y_limit;
                        }

                        SDL_Rect src_rect = {0, src_y, width, height};
                        SDL_Rect dest_rect = {
                            static_cast<Sint16>((SCREEN_WIDTH - width) / 2),
                            dst_y,
                            0,
                            0
                        };
                        SDL_BlitSurface(surface, &src_rect, dest_surface, &dest_rect);
                    }
                }
            }
        }
        else
        {
            break;
        }

        line_y += line_height;
    }

    if (state->token_view_styling.get_show_title_bar())
    {
        TTF_Font *footer_font = cached_load_font(state->sys_styling.get_font_name(), 18);
        const int footer_top = state->line_pxl_limit_y();
        const int footer_height = SCREEN_HEIGHT - footer_top;
        const auto centered_y = [footer_top, footer_height](const SDL_Surface* surface) {
            return static_cast<Sint16>(footer_top + std::max(0, (footer_height - surface->h) / 2));
        };
        SDL_Rect title_crop_rect = {0, 0, 0, static_cast<Uint16>(footer_height)};

        // Progress
        {
            char percent_str[32];
            snprintf(percent_str, sizeof(percent_str), " %d%%", state->title_progress_percent);

            SDL_Surface *page_surface = TTF_RenderUTF8_Shaded(footer_font, percent_str, theme.secondary_text, theme.background);
            if (!page_surface) return true;

            SDL_Rect dest_rect = {
                static_cast<Sint16>(SCREEN_WIDTH - page_surface->w - line_padding),
                centered_y(page_surface),
                0, 0
            };
            title_crop_rect.w = SCREEN_WIDTH - line_padding * 2 - page_surface->w;

            SDL_BlitSurface(page_surface, nullptr, dest_surface, &dest_rect);
            SDL_FreeSurface(page_surface);
        }

        // Keep the chapter title to the left of the centered clock.
        const int center_x = SCREEN_WIDTH / 2;
        SDL_Surface *clock_surface = TTF_RenderUTF8_Shaded(footer_font, state->clock_text.c_str(), theme.secondary_text, theme.background);
        if (clock_surface) {
            int clock_x = center_x - clock_surface->w / 2;
            title_crop_rect.w = static_cast<Uint16>(std::max(0, clock_x - line_padding * 2));
            SDL_Rect clock_dest = {static_cast<Sint16>(clock_x), centered_y(clock_surface), 0, 0};
            SDL_BlitSurface(clock_surface, nullptr, dest_surface, &clock_dest);
            SDL_FreeSurface(clock_surface);
        }

        // Toc item
        if (state->title.size() > 0)
        {
            SDL_Surface *surface = TTF_RenderUTF8_Shaded(footer_font, state->title.c_str(), theme.secondary_text, theme.background);
            if (surface) {
                SDL_Rect dest_rect = {static_cast<Sint16>(line_padding), centered_y(surface), 0, 0};
                SDL_BlitSurface(surface, &title_crop_rect, dest_surface, &dest_rect);
                SDL_FreeSurface(surface);
            }
        }
    }

    return true;
}

// Adjust scroll amount to avoid going beyond start or end of book.
static int get_bounded_scroll_amount(TokenLineScroller &line_scroller, int num_display_lines, int num_lines)
{
    {
        // if start/end of book is within reach, make sure it is discovered
        line_scroller.get_line_relative(num_display_lines);
        line_scroller.get_line_relative(-num_display_lines);
    }

    int cur_line = line_scroller.get_line_number();
    int new_line = cur_line + num_lines;

    auto end_line = line_scroller.end_line_number();
    if (end_line)
    {
        new_line = std::min(
            *end_line - num_display_lines,
            new_line
        );
    }

    auto first_line = line_scroller.first_line_number();
    if (first_line)
    {
        new_line = std::max(
            *first_line,
            new_line
        );
    }

    return new_line - cur_line;
}

void TokenView::scroll(int num_lines)
{
    num_lines = get_bounded_scroll_amount(
        state->line_scroller,
        state->num_text_display_lines(),
        num_lines
    );
    if (num_lines != 0)
    {
        state->needs_render = true;
        state->line_scroller.seek_lines_relative(num_lines);
        if (state->on_scroll)
        {
            state->on_scroll(get_address());
        }
    }
}

void TokenView::on_keypress(SDLKey key)
{
    switch (key) {
        case SW_BTN_START:
            state->auto_scroll = !state->auto_scroll;
            state->auto_last_tick = SDL_GetTicks();
            state->auto_elapsed = 0;
            state->auto_offset = 0;
            state->needs_render = true;
            break;
        case SW_BTN_UP:
            scroll(-1);
            break;
        case SW_BTN_DOWN:
            scroll(1);
            break;
        case SW_BTN_L1:
        case SW_BTN_R1:
        case SW_BTN_L2:
        case SW_BTN_R2:
            {
                auto [l_key, r_key] = get_shoulder_keymap_lr(
                    state->sys_styling.get_shoulder_keymap()
                );

                if (key == l_key)
                {
                    key = SW_BTN_LEFT;
                }
                else if (key == r_key)
                {
                    key = SW_BTN_RIGHT;
                }
            }
            // fallthrough
        case SW_BTN_LEFT:
        case SW_BTN_RIGHT:
            if (key == SW_BTN_LEFT)
            {
                scroll(-state->num_text_display_lines());
            }
            else if (key == SW_BTN_RIGHT)
            {
                scroll(state->num_text_display_lines());
            }
            break;
        default:
            break;
    }
}

void TokenView::on_screen_resized()
{
    stop_auto_scroll();
    state->line_scroller.reset_buffer();
    state->needs_render = true;
}

bool TokenView::is_auto_scrolling() const
{
    return state->auto_scroll;
}

void TokenView::stop_auto_scroll()
{
    if (state->auto_scroll || state->auto_offset)
    {
        state->auto_scroll = false;
        state->auto_elapsed = 0;
        state->auto_offset = 0;
        state->needs_render = true;
    }
}

bool TokenView::on_tick(uint32_t now_ms)
{
    bool clock_changed = false;
    if (state->token_view_styling.get_show_title_bar() &&
        (state->clock_text.empty() || now_ms - state->clock_last_check >= 1000)) {
        state->clock_last_check = now_ms;
        std::time_t now = std::time(nullptr);
        std::tm local{};
        char buffer[6] = "--:--";
        if (localtime_r(&now, &local)) std::strftime(buffer, sizeof(buffer), "%H:%M", &local);
        if (state->clock_text != buffer) {
            state->clock_text = buffer;
            state->needs_render = true;
            clock_changed = true;
        }
    }
    if (!state->auto_scroll) return clock_changed;
    const uint32_t elapsed = std::min(now_ms - state->auto_last_tick, uint32_t(250));
    state->auto_last_tick = now_ms;
    state->auto_elapsed += elapsed;
    if (state->auto_elapsed >= 5000)
    {
        state->auto_elapsed -= 5000;
        int previous_line = state->line_scroller.get_line_number();
        scroll(1);
        if (state->line_scroller.get_line_number() == previous_line)
        {
            stop_auto_scroll();
            return true;
        }
    }
    const int next_offset = brick_layout::scroll_offset(state->auto_elapsed, state->line_height);
    if (next_offset == state->auto_offset && !state->needs_render) return false;
    state->auto_offset = next_offset;
    state->needs_render = true;
    return true;
}

void TokenView::on_keyheld(SDLKey key, uint32_t held_time_ms)
{
    switch (key) {
        case SW_BTN_UP:
        case SW_BTN_DOWN:
            if (state->line_scroll_throttle(held_time_ms))
            {
                on_keypress(key);
            }
            break;
        case SW_BTN_LEFT:
        case SW_BTN_RIGHT:
        case SW_BTN_L1:
        case SW_BTN_R1:
        case SW_BTN_L2:
        case SW_BTN_R2:
            if (state->page_scroll_throttle(held_time_ms))
            {
                on_keypress(key);
            }
            break;
        default:
            break;
    }
}

bool TokenView::is_done()
{
    return false;
}

DocAddr TokenView::get_address() const
{
    const DisplayLine *line = state->line_scroller.get_line_relative(0);
    if (line)
    {
        return line->address;
    }
    return 0;
}

void TokenView::seek_to_address(DocAddr address)
{
    state->line_scroller.seek_to_address(address);
    state->needs_render = true;
}

void TokenView::set_title(const std::string &title)
{
    if (title != state->title)
    {
        state->title = title;
        state->needs_render = true;
    }
}

void TokenView::set_title_progress(int percent)
{
    if (percent != state->title_progress_percent)
    {
        state->title_progress_percent = percent;
        state->needs_render = true;
    }
}

void TokenView::set_on_scroll(std::function<void(DocAddr)> callback)
{
    state->on_scroll = callback;
}
