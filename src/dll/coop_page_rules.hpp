// How the hand moves on a page of co-op settings (coop_settings.hpp): the sections on the left, the chosen one's table on the
// right. The same on the title (native_config.cpp) and in the pause menu (coop_menu.cpp).
#pragma once

namespace kh2coop::coop_page {

enum class Use {
    kLook,    // its table is only shown
    kChange,  // its lines' choices are changed: left and right, Confirm the next one
    kPick,    // its lines are picked with Confirm
    kAct,     // Confirm on the section itself does something
};
struct Section {
    Use use = Use::kLook;
    int lines = 0;
};
enum class Button { kNone, kUp, kDown, kLeft, kRight, kConfirm, kBack };
enum class Does {
    kNothing,
    kMoved,    // the hand
    kEntered,  // into the table
    kLeft,     // the table, back to the sections
    kStep,     // the line's choice by `by`
    kPicked,   // the line
    kActed,    // the section
    kClosed,   // the page
};
struct Hand {
    int section = 0;
    int line = -1;  // of the section's table; -1: on the sections
};
struct Step {
    Does does = Does::kNothing;
    int by = 0;
};

constexpr int Wrapped(int at, int count) { return count < 1 ? 0 : (at % count + count) % count; }

// A table can get shorter while the hand is in it (a friend went offline), and the last section can go: the hand never slips
// into another section's table.
constexpr void Keep(Hand& hand, const Section* sections, int count) {
    if (hand.section < 0 || hand.section >= count) hand = {count - 1, -1};
    if (hand.line >= sections[hand.section].lines) hand.line = sections[hand.section].lines - 1;
    if (sections[hand.section].use != Use::kChange && sections[hand.section].use != Use::kPick) hand.line = -1;
}

constexpr Step Press(Hand& hand, const Section* sections, int count, Button button) {
    if (count < 1) return {button == Button::kBack ? Does::kClosed : Does::kNothing};
    Keep(hand, sections, count);
    const Section& section = sections[hand.section];
    const int by = button == Button::kUp || button == Button::kLeft ? -1 : 1;
    if (hand.line < 0) {
        switch (button) {
            case Button::kUp:
            case Button::kDown:
                if (count < 2) return {};
                hand.section = Wrapped(hand.section + by, count);
                return {Does::kMoved};
            case Button::kRight:
            case Button::kConfirm:
                if (section.use == Use::kAct) return {button == Button::kConfirm ? Does::kActed : Does::kNothing};
                if (section.use == Use::kLook || section.lines < 1) return {};
                hand.line = 0;
                return {Does::kEntered};
            case Button::kBack: return {Does::kClosed};
            default: return {};
        }
    }
    switch (button) {
        case Button::kUp:
        case Button::kDown:
            if (section.lines < 2) return {};
            hand.line = Wrapped(hand.line + by, section.lines);
            return {Does::kMoved};
        case Button::kLeft:
        case Button::kRight: return section.use == Use::kChange ? Step{Does::kStep, by} : Step{};
        case Button::kConfirm: return section.use == Use::kChange ? Step{Does::kStep, 1} : Step{Does::kPicked};
        case Button::kBack: hand.line = -1; return {Does::kLeft};
        default: return {};
    }
}

}  // namespace kh2coop::coop_page
