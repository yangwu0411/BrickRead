#ifndef BRICK_LAYOUT_H_
#define BRICK_LAYOUT_H_

#include <algorithm>
#include <cstdint>

namespace brick_layout {

struct VerticalClip {
    int source_y;
    int destination_y;
    int height;
};

inline VerticalClip clip_line(int top, int line_height, int bottom_limit)
{
    const int source_y = std::max(0, -top);
    const int destination_y = std::max(0, top);
    const int height = std::max(0, std::min(line_height - source_y,
                                            bottom_limit - destination_y));
    return {source_y, destination_y, height};
}

inline int scroll_offset(uint32_t elapsed_ms, int line_height)
{
    return static_cast<int>(static_cast<uint64_t>(elapsed_ms) * line_height / 5000);
}

}
#endif
