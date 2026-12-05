#pragma once
#include <algorithm>
#include <filesystem>
#include <system_error>
#include <vector>

namespace folder_delete {
namespace fs = std::filesystem;
inline bool is_inside(const fs::path& candidate,const fs::path& root) {
    auto relative=candidate.lexically_normal().lexically_relative(root.lexically_normal());
    return !relative.empty() && relative != "." && *relative.begin() != "..";
}
inline bool erase_folder(const fs::path& root,const fs::path& target,std::vector<fs::path>& favorites) {
    if (!is_inside(target,root)) return false;
    std::error_code ec;
    auto status=fs::symlink_status(target,ec);
    if (ec || !fs::is_directory(status)) return false;
    auto removed=fs::remove_all(target,ec);
    if (ec || removed == 0) return false;
    favorites.erase(std::remove_if(favorites.begin(),favorites.end(),[&](const fs::path& p) {
        return is_inside(p,target);
    }),favorites.end());
    return true;
}
}
