#include "reader/brick_layout.h"
#include <cassert>
#include <iostream>

int main()
{
    using namespace brick_layout;
    auto top = clip_line(-10, 57, 731);
    assert(top.source_y == 10 && top.destination_y == 0 && top.height == 47);
    auto bottom = clip_line(700, 57, 731);
    assert(bottom.source_y == 0 && bottom.destination_y == 700 && bottom.height == 31);
    assert(clip_line(750, 57, 731).height == 0);
    assert(clip_line(-80, 57, 731).height == 0);
    assert(clip_line(700, 57, 768).height == 57);
    assert(scroll_offset(0, 61) == 0);
    assert(scroll_offset(2500, 61) == 30);
    assert(scroll_offset(4999, 61) == 60);
    assert(scroll_offset(5000, 61) == 61);
    std::cout << "Brick reader layout checks passed\n";
}
