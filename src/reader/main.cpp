#include "./config.h"
#include "./font_catalog.h"
#include "./settings_store.h"
#include "./shoulder_keymap.h"
#include "./state_store.h"
#include "./system_styling.h"
#include "./color_theme_def.h"
#include "./view_stack.h"
#include "./views/file_selector.h"
#include "./views/reader_bootstrap_view.h"
#include "./views/reader_view.h"
#include "extern/rotozoom/SDL_rotozoom.h"
#include "./views/settings_view.h"
#include "./views/token_view/token_view_styling.h"
#include "filetypes/open_doc.h"
#include "sys/keymap.h"
#include "sys/screen.h"
#include "util/fps_limiter.h"
#include "util/held_key_tracker.h"
#include "util/key_value_file.h"
#include "util/math.h"
#include "util/sdl_font_cache.h"
#include "util/sdl_pointer.h"
#include "util/task_queue.h"
#include "util/timer.h"

#include <libxml/parser.h>
#include <SDL/SDL.h>

#include <csignal>
#include <iostream>
#include <sstream>
#include <iomanip>
#include <algorithm>

namespace
{

void initialize_views(ViewStack &view_stack, StateStore &state_store, SystemStyling &sys_styling, TokenViewStyling &token_view_styling, TaskQueue &task_queue, const std::filesystem::path &store_path, const std::filesystem::path &library_root)
{
    auto browse_path = state_store.get_current_browse_path().value_or(DEFAULT_BROWSE_PATH);
    std::shared_ptr<FileSelector> fs = std::make_shared<FileSelector>(
        browse_path,
        sys_styling,
        store_path / "favorites.txt",
        library_root,
        state_store.get_setting("last_opened_book").value_or("")
    );

    auto load_book = [&view_stack, &state_store, &sys_styling, &token_view_styling, &task_queue](std::filesystem::path path) {
        if (!std::filesystem::exists(path) || !file_type_is_supported(path))
        {
            return;
        }

        view_stack.push(
            std::make_shared<ReaderBootstrapView>(
                path,
                sys_styling,
                token_view_styling,
                view_stack,
                state_store,
                [&task_queue](task_func task){ task_queue.submit(task); }
            )
        );
    };

    fs->set_home_status_provider([&state_store]() {
        return std::make_pair(state_store.get_setting("last_opened_book").value_or(""), state_store.get_setting("last_opened_progress").value_or(""));
    });
    fs->set_recent_provider([&state_store]() {
        std::vector<std::pair<std::string,std::string>> result;
        std::istringstream input(state_store.get_setting("recent_history").value_or(""));
        std::string path,id;
        while (input >> std::quoted(path) >> std::quoted(id)) {
            result.emplace_back(path,state_store.get_setting("recent_progress_"+id).value_or(""));
        }
        auto last=state_store.get_setting("last_opened_book").value_or("");
        if (!last.empty() && std::none_of(result.begin(),result.end(),[&](const auto& item){return item.first==last;}))
            result.insert(result.begin(),{last,state_store.get_setting("last_opened_progress").value_or("")});
        return result;
    });
    fs->set_on_file_selected(load_book);
    fs->set_on_file_focus([&state_store](std::string path) {
        state_store.set_current_browse_path(path);
    });

    view_stack.push(fs);

    if (state_store.get_current_book_path())
    {
        load_book(state_store.get_current_book_path().value());
    }
}

class SystemKeyChordTracker
{
    bool _menu_held = false;
    bool _select_held = false;

    bool _exit_on_menu_release = false;
    bool _exit_requested = false;

public:

    // Report keypress event. Return filtered key code.
    SDLKey on_keypress(SDLKey key)
    {
        // Block any other keys while special key is held
        SDLKey filtered_key = (_menu_held || _select_held) ? SDLK_UNKNOWN : key;

        if (key == SW_BTN_SELECT)
        {
            _select_held = true;
        }

        if (key == SW_BTN_MENU)
        {
            _menu_held = true;
            _exit_on_menu_release = true;
        }
        else
        {
            // Cancel app exit if a menu chord was used (e.g. change brightness)
            _exit_on_menu_release = false;
        }

        return filtered_key;
    }

    // Report keyrelease event.
    void on_keyrelease(SDLKey key)
    {
        if (key == SW_BTN_MENU)
        {
            _menu_held = false;

            if (_exit_on_menu_release)
            {
                _exit_requested = true;
            }
        }
        else if (key == SW_BTN_SELECT)
        {
            _select_held = false;
        }
    }

    bool exit_requested() const
    {
        return _exit_requested;
    }
};

bool quit = false;

void signal_handler(int)
{
    quit = true;
}

const char *CONFIG_KEY_STORE_PATH = "store_path";

std::unordered_map<std::string, std::string> load_config_with_defaults()
{
    const char* local_config = SDL_getenv("BRICKREAD_CONFIG");
    auto config = load_key_value(local_config ? local_config : CONFIG_FILE_PATH);
    config.try_emplace(CONFIG_KEY_STORE_PATH, FALLBACK_STORE_PATH);
    return config;
}

} // namespace

int main(int, char *[])
{
    signal(SIGINT, signal_handler);
    signal(SIGTERM, signal_handler);

    if (char* env_screen_width = SDL_getenv("SCREEN_WIDTH")) {
        int new_width = atoi(env_screen_width);
        if (100 < new_width && new_width < 4096)
            SCREEN_WIDTH = static_cast<unsigned int>(new_width);
    }

    if (char* env_screen_height = SDL_getenv("SCREEN_HEIGHT")) {
        int new_height = atoi(env_screen_height);
        if (100 < new_height && new_height < 4096)
            SCREEN_HEIGHT = static_cast<unsigned int>(new_height);
    }

    std::cout << "Screen Size: " << SCREEN_WIDTH << "x" << SCREEN_HEIGHT << std::endl;

    // SDL Init
    SDL_Init(SDL_INIT_VIDEO);
    SDL_ShowCursor(SDL_DISABLE);
    TTF_Init();

    // Surfaces
    const int physical_width = SCREEN_WIDTH, physical_height = SCREEN_HEIGHT;
    int rotation = 0;
    SDL_Surface *rotated_buffer = nullptr;
    SDL_Surface *video = SDL_SetVideoMode(SCREEN_WIDTH, SCREEN_HEIGHT, 32, SDL_HWSURFACE);
    SDL_Surface *screen = SDL_CreateRGBSurface(SDL_HWSURFACE, SCREEN_WIDTH, SCREEN_HEIGHT, 32, 0, 0, 0, 0);
    set_render_surface_format(screen->format);

    auto config = load_config_with_defaults();
    StateStore state_store(config[CONFIG_KEY_STORE_PATH]);

    // Preload & check fonts
    auto init_font_name = get_valid_font_name(settings_get_font_name(state_store).value_or(DEFAULT_FONT_NAME));
    auto init_font_size = bound(settings_get_font_size(state_store).value_or(DEFAULT_FONT_SIZE), MIN_FONT_SIZE, MAX_FONT_SIZE);
    if (
        !cached_load_font(SYSTEM_FONT, init_font_size, FontLoadErrorOpt::NoThrow) ||
        !cached_load_font(init_font_name, init_font_size, FontLoadErrorOpt::NoThrow)
    )
    {
        std::cerr << "Failed to load one or more fonts" << std::endl;
        return 1;
    }

    // System styling
    SystemStyling sys_styling(
        init_font_name,
        init_font_size,
        get_valid_theme(settings_get_color_theme(state_store).value_or(DEFAULT_COLOR_THEME)),
        get_valid_shoulder_keymap(settings_get_shoulder_keymap(state_store).value_or(DEFAULT_SHOULDER_KEYMAP))
    );
    sys_styling.subscribe_to_changes([&state_store, &sys_styling](SystemStyling::ChangeId) {
        // Persist changes
        settings_set_color_theme(state_store, sys_styling.get_color_theme());
        settings_set_font_name(state_store, sys_styling.get_font_name());
        settings_set_font_size(state_store, sys_styling.get_font_size());
        settings_set_shoulder_keymap(state_store, sys_styling.get_shoulder_keymap());
    });

    // Text Styling
    TokenViewStyling token_view_styling(
        settings_get_show_title_bar(state_store).value_or(DEFAULT_SHOW_PROGRESS),
        settings_get_progress_reporting(state_store).value_or(DEFAULT_PROGRESS_REPORTING)
    );
    if (auto v = state_store.get_setting("line_spacing")) {
        try { token_view_styling.set_line_spacing(std::stoi(*v)); } catch (...) {}
    }
    if (auto v = state_store.get_setting("letter_spacing")) {
        try { token_view_styling.set_letter_spacing(std::stoi(*v)); } catch (...) {}
    }
    token_view_styling.subscribe_to_changes([&token_view_styling, &state_store]() {
        // Persist changes
        settings_set_show_title_bar(state_store, token_view_styling.get_show_title_bar());
        settings_set_progress_reporting(state_store, token_view_styling.get_progress_reporting());
        state_store.set_setting("line_spacing", std::to_string(token_view_styling.get_line_spacing()));
        state_store.set_setting("letter_spacing", std::to_string(token_view_styling.get_letter_spacing()));
    });

    // Setup views
    TaskQueue task_queue;
    ViewStack view_stack;
    initialize_views(view_stack, state_store, sys_styling, token_view_styling, task_queue, config[CONFIG_KEY_STORE_PATH], config.count("library_root") ? config["library_root"] : "");

    std::shared_ptr<SettingsView> settings_view = std::make_shared<SettingsView>(
        sys_styling,
        token_view_styling,
        state_store,
        SYSTEM_FONT
    );

    // Track held keys
    HeldKeyTracker held_key_tracker(
        {
            SW_BTN_UP,
            SW_BTN_DOWN,
            SW_BTN_LEFT,
            SW_BTN_RIGHT,
            SW_BTN_L1,
            SW_BTN_R1,
            SW_BTN_L2,
            SW_BTN_R2
        }
    );
    SystemKeyChordTracker chord_tracker;

    // Directional input follows the visible screen when the device is turned.
    auto orient_direction = [&rotation](SDLKey key) {
        int direction;
        if (key == SW_BTN_UP) direction = 0;
        else if (key == SW_BTN_RIGHT) direction = 1;
        else if (key == SW_BTN_DOWN) direction = 2;
        else if (key == SW_BTN_LEFT) direction = 3;
        else return key;
        const SDLKey keys[] = {SW_BTN_UP, SW_BTN_RIGHT, SW_BTN_DOWN, SW_BTN_LEFT};
        return keys[(direction + rotation) % 4];
    };
    auto key_held_callback = [&view_stack, &orient_direction](SDLKey key, uint32_t held_ms) {
        view_stack.on_keyheld(orient_direction(key), held_ms);
    };

    // Timing
    Timer idle_timer;
    FPSLimiter limit_fps(TARGET_FPS);
    const uint32_t avg_loop_time = 1000 / TARGET_FPS;

    auto set_rotation = [&](int direction) {
        direction = (direction + 4) % 4;
        int width = direction % 2 ? physical_height : physical_width;
        int height = direction % 2 ? physical_width : physical_height;
        SDL_Surface *next = SDL_CreateRGBSurface(SDL_SWSURFACE, width, height, 32, 0, 0, 0, 0);
        if (!next) return false;
        SDL_Surface *next_rotated = nullptr;
        if (direction != 0) {
            next_rotated = SDL_CreateRGBSurface(SDL_SWSURFACE, physical_width, physical_height, 32,
                next->format->Rmask, next->format->Gmask, next->format->Bmask, next->format->Amask);
            if (!next_rotated) { SDL_FreeSurface(next); return false; }
        }
        if (rotated_buffer) SDL_FreeSurface(rotated_buffer);
        rotated_buffer = next_rotated;
        SDL_FreeSurface(screen); screen = next;
        SCREEN_WIDTH = static_cast<unsigned short>(width);
        SCREEN_HEIGHT = static_cast<unsigned short>(height);
        set_render_surface_format(screen->format);
        rotation = direction;
        return true;
    };
    auto present_screen = [&]() {
        if (rotation == 0) {
            SDL_BlitSurface(screen, nullptr, video, nullptr);
        } else {
            if (rotated_buffer && SDL_LockSurface(screen) == 0) {
                if (SDL_LockSurface(rotated_buffer) == 0) {
                    const Uint8 *src_pixels = static_cast<const Uint8*>(screen->pixels);
                    Uint8 *dst_pixels = static_cast<Uint8*>(rotated_buffer->pixels);
                    if (rotation == 2) {
                        for (int dy = 0; dy < physical_height; ++dy) {
                            Uint32 *dst = reinterpret_cast<Uint32*>(dst_pixels + dy * rotated_buffer->pitch);
                            const Uint32 *src = reinterpret_cast<const Uint32*>(src_pixels + (screen->h - 1 - dy) * screen->pitch);
                            for (int dx = 0; dx < physical_width; ++dx) dst[dx] = src[screen->w - 1 - dx];
                        }
                    } else {
                        // Transpose in cache-sized tiles to avoid repeatedly fetching entire source rows.
                        constexpr int tile = 32;
                        for (int by = 0; by < physical_height; by += tile)
                            for (int bx = 0; bx < physical_width; bx += tile)
                                for (int dy = by; dy < std::min(by + tile, physical_height); ++dy) {
                                    Uint32 *dst = reinterpret_cast<Uint32*>(dst_pixels + dy * rotated_buffer->pitch);
                                    const int sx = rotation == 1 ? screen->w - 1 - dy : dy;
                                    for (int dx = bx; dx < std::min(bx + tile, physical_width); ++dx) {
                                        const int sy = rotation == 1 ? dx : screen->h - 1 - dx;
                                        dst[dx] = reinterpret_cast<const Uint32*>(src_pixels + sy * screen->pitch)[sx];
                                    }
                                }
                    }
                    SDL_UnlockSurface(rotated_buffer);
                    SDL_BlitSurface(rotated_buffer, nullptr, video, nullptr);
                }
                SDL_UnlockSurface(screen);
            }
        }
        SDL_Flip(video);
    };

    surface_unique_ptr opening_cover;
    bool opening_active=false; uint32_t opening_started=0;
    auto capture_book_opening = [&](const std::shared_ptr<View>& previous) {
        auto shelf=std::dynamic_pointer_cast<FileSelector>(previous);
        if (shelf && std::dynamic_pointer_cast<ReaderBootstrapView>(view_stack.top_view())) {
            opening_cover.reset(shelf->copy_selected_cover(screen)); opening_active=false;
        }
    };
    auto draw_book_opening = [&](uint32_t elapsed) {
        if (!opening_cover || elapsed>=420) return;
        int height=SCREEN_HEIGHT;
        int width=std::max(1,static_cast<int>(SCREEN_WIDTH)*static_cast<int>(420-elapsed)/420);
        SDL_Rect crop{0,0,static_cast<Uint16>(opening_cover->w),static_cast<Uint16>(opening_cover->h)};
        if (opening_cover->w*static_cast<int>(SCREEN_HEIGHT) < opening_cover->h*static_cast<int>(SCREEN_WIDTH)) {
            int crop_h=std::max(1,opening_cover->w*static_cast<int>(SCREEN_HEIGHT)/static_cast<int>(SCREEN_WIDTH));
            crop.y=static_cast<Sint16>((opening_cover->h-crop_h)/2); crop.h=static_cast<Uint16>(crop_h);
        } else {
            int crop_w=std::max(1,opening_cover->h*static_cast<int>(SCREEN_WIDTH)/static_cast<int>(SCREEN_HEIGHT));
            crop.x=static_cast<Sint16>((opening_cover->w-crop_w)/2); crop.w=static_cast<Uint16>(crop_w);
        }
        surface_unique_ptr scaled{SDL_CreateRGBSurface(SDL_SWSURFACE,width,height,32,
            opening_cover->format->Rmask,opening_cover->format->Gmask,opening_cover->format->Bmask,opening_cover->format->Amask)};
        if (!scaled || SDL_SoftStretch(opening_cover.get(),&crop,scaled.get(),nullptr)!=0) return;
        SDL_SetAlpha(scaled.get(),SDL_SRCALPHA,static_cast<Uint8>(255*(420-elapsed)/420));
        SDL_Rect dest{static_cast<Sint16>((SCREEN_WIDTH-width)/2),static_cast<Sint16>((SCREEN_HEIGHT-height)/2),0,0};
        SDL_BlitSurface(scaled.get(),nullptr,screen,&dest);
    };

    // Initial render
    view_stack.render(screen, true);
    present_screen();

    while (!quit)
    {
        bool ran_user_code = task_queue.drain();
        if (opening_cover && !opening_active && !std::dynamic_pointer_cast<ReaderBootstrapView>(view_stack.top_view()) &&
            !std::dynamic_pointer_cast<ReaderView>(view_stack.top_view())) {
            opening_cover.reset();
        }
        if (opening_cover && !opening_active && std::dynamic_pointer_cast<ReaderView>(view_stack.top_view())) {
            opening_active=true; opening_started=SDL_GetTicks();
        }
        if (opening_active && SDL_GetTicks()-opening_started>=420) {opening_active=false; opening_cover.reset(); ran_user_code=true;}
        if (opening_active) ran_user_code=true;

        SDL_Event event;
        while (SDL_PollEvent(&event))
        {
            switch (event.type)
            {
                case SDL_QUIT:
                    quit = true;
                    break;
                case SDL_KEYDOWN:
                    {
                        idle_timer.reset();

                        SDLKey key = orient_direction(chord_tracker.on_keypress(event.key.keysym.sym));
                        if (opening_active && key!=SDLK_F1) {opening_active=false; opening_cover.reset();}

                        // F1 is the Brick's physical brightness button; let the
                        // system handle it without interrupting auto-reading.
                        if (key == SDLK_F1) break;

                        if (key == SW_BTN_POWER)
                        {
                            state_store.flush();
                        }
                        else
                        {
                            const auto top_view = view_stack.top_view();
                            const auto reading = std::dynamic_pointer_cast<ReaderView>(top_view);
                            const bool in_settings = top_view == settings_view;
                            const auto rotation_reader = in_settings ? settings_view->get_active_reader() : reading;
                            if (rotation_reader && (key == SW_BTN_L2 || key == SW_BTN_R2)) {
                                if (set_rotation(rotation + (key == SW_BTN_L2 ? 1 : -1))) {
                                    const bool resume_auto = in_settings && rotation_reader->is_auto_scrolling();
                                    rotation_reader->on_screen_resized();
                                    if (resume_auto && !rotation_reader->is_auto_scrolling())
                                        rotation_reader->on_keypress(SW_BTN_START);
                                }
                            } else if (!(reading && key == SDLK_k)) {
                                view_stack.on_keypress(key);
                            }

                            auto bookshelf = std::dynamic_pointer_cast<FileSelector>(view_stack.top_view());
                            if (key == SDLK_k && (!bookshelf || (!bookshelf->is_home_screen() && !bookshelf->is_randomizing())))
                            {
                                if (view_stack.top_view() != settings_view)
                                {
                                    settings_view->unterminate(reading);
                                    view_stack.push(settings_view);
                                }
                                else
                                {
                                    settings_view->terminate();
                                }
                            }

                            ran_user_code = true;
                        }
                    }
                    break;
                case SDL_KEYUP:
                    {
                        SDLKey key = event.key.keysym.sym;
                        chord_tracker.on_keyrelease(key);
                    }
                    break;
                default:
                    break;
            }
        }

        quit = quit || chord_tracker.exit_requested();

        held_key_tracker.accumulate(avg_loop_time); // Pretend perfect loop timing for event firing consistency
        ran_user_code = held_key_tracker.for_longest_held(key_held_callback) || ran_user_code;

        if (auto active_view = view_stack.top_view())
        {
            auto shelf = std::dynamic_pointer_cast<FileSelector>(active_view);
            const bool was_randomizing = shelf && shelf->is_randomizing();
            ran_user_code = active_view->on_tick(SDL_GetTicks()) || ran_user_code;
            if (was_randomizing)
                capture_book_opening(active_view);
        }

        if (ran_user_code)
        {
            bool force_render = view_stack.pop_completed_views();

            if (view_stack.is_done())
            {
                quit = true;
            }

            if (rotation != 0 && std::dynamic_pointer_cast<FileSelector>(view_stack.top_view())) {
                if (set_rotation(0)) force_render = true;
            }
            if (view_stack.render(screen, force_render || opening_active))
            {
                if (opening_active) draw_book_opening(SDL_GetTicks()-opening_started);
                present_screen();
            }
        }

        if (!quit)
        {
            limit_fps();
        }

        if (idle_timer.elapsed_sec() >= IDLE_SAVE_TIME_SEC)
        {
            // Make sure state is saved in case device auto-powers down. Don't seem
            // to get a signal on miyoo mini when this happens.
            state_store.flush();
            idle_timer.reset();
        }
    }

    view_stack.shutdown();
    state_store.flush();

    // Keep both display buffers on the last visible frame before SDL releases
    // the framebuffer; otherwise an earlier reading page may flash on exit.
    present_screen();
    present_screen();
    if (rotated_buffer) SDL_FreeSurface(rotated_buffer);
    SDL_FreeSurface(screen);
    SDL_Quit();
    xmlCleanupParser();
    
    return 0;
}
