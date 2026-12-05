#ifndef FILE_SELECTOR_H_
#define FILE_SELECTOR_H_

#include "reader/view.h"

#include <SDL/SDL_video.h>

#include <functional>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

struct FSState;
struct SystemStyling;

class FileSelector: public View
{
    std::unique_ptr<FSState> state;

public:
    // Expects to receive a path to a file, or directory with trailing separator.
    FileSelector(std::filesystem::path path, SystemStyling &styling, std::filesystem::path favorites_file, std::filesystem::path library_root, std::filesystem::path last_book);
    virtual ~FileSelector();

    bool render(SDL_Surface *dest_surface, bool force_render) override;
    bool is_done() override;
    bool is_home_screen() const;
    bool is_randomizing() const;
    SDL_Surface* copy_selected_cover(SDL_Surface* screen) const;
    bool on_tick(uint32_t now_ms) override;
    void on_keypress(SDLKey key) override;
    void on_keyheld(SDLKey key, uint32_t held_time_ms) override;

    void set_home_status_provider(std::function<std::pair<std::string,std::string>()> provider);
    void set_recent_provider(std::function<std::vector<std::pair<std::string,std::string>>()> provider);
    void set_on_file_selected(std::function<void(const std::filesystem::path &)> on_file_selected);
    void set_on_file_focus(std::function<void(const std::filesystem::path &)> on_file_focus);
};

#endif
