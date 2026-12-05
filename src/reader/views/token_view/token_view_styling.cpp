#include "./token_view_styling.h"

#include <unordered_map>
#include <algorithm>

struct TokenViewStylingState
{
    bool show_title_bar;
    int line_spacing = 0;
    int letter_spacing = 0;
    ProgressReporting progress_reporting;

    uint32_t next_subscriber_id = 1;
    std::unordered_map<uint32_t, std::function<void()>> subscribers;

    TokenViewStylingState(bool show_title_bar, ProgressReporting progress_reporting)
        : show_title_bar(show_title_bar), progress_reporting(progress_reporting)
    {}
};

TokenViewStyling::TokenViewStyling(bool show_title_bar, ProgressReporting progress_reporting)
    : state(std::make_unique<TokenViewStylingState>(show_title_bar, progress_reporting))
{
}

TokenViewStyling::~TokenViewStyling()
{
}

void TokenViewStyling::notify_subscribers() const
{
    for (auto &sub: state->subscribers)
    {
        sub.second();
    }
}

bool TokenViewStyling::get_show_title_bar() const
{
    return state->show_title_bar;
}

void TokenViewStyling::set_show_title_bar(bool show_title_bar)
{
    if (state->show_title_bar != show_title_bar)
    {
        state->show_title_bar = show_title_bar;
        notify_subscribers();
    }
}

ProgressReporting TokenViewStyling::get_progress_reporting() const
{
    return state->progress_reporting;
}

void TokenViewStyling::set_progress_reporting(ProgressReporting progress_reporting)
{
    if (state->progress_reporting != progress_reporting)
    {
        state->progress_reporting = progress_reporting;
        notify_subscribers();
    }
}

int TokenViewStyling::get_line_spacing() const { return state->line_spacing; }
void TokenViewStyling::set_line_spacing(int value) {
    value = std::clamp(value, 0, 30);
    if (state->line_spacing != value) { state->line_spacing = value; notify_subscribers(); }
}
int TokenViewStyling::get_letter_spacing() const { return state->letter_spacing; }
void TokenViewStyling::set_letter_spacing(int value) {
    value = std::clamp(value, 0, 6);
    if (state->letter_spacing != value) { state->letter_spacing = value; notify_subscribers(); }
}

uint32_t TokenViewStyling::subscribe_to_changes(std::function<void()> callback)
{
    uint32_t sub_id = state->next_subscriber_id++;
    state->subscribers[sub_id] = callback;
    return sub_id;
}

void TokenViewStyling::unsubscribe_from_changes(uint32_t sub_id)
{
    state->subscribers.erase(sub_id);
}
