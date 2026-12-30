#pragma once
// A short message on the game's own screen: which words go on which line. No game calls (tools/test_notice_rules.cpp).

#include <cstddef>
#include <string>
#include <vector>

namespace kh2coop::notice_rules {

// The text in the letters the game's font has. A name of which nothing is left becomes "a player".
inline std::string Plain(const wchar_t* text) {
    std::string plain;
    bool wasName = false;  // the word before was such a name: another word of it adds nothing
    for (const wchar_t* c = text; *c;) {
        std::string word;
        bool lost = false, letter = false;
        for (; *c && *c != L' '; ++c) {
            if (*c >= 0x80) {
                lost = true;
                continue;
            }
            letter = letter || (*c >= L'0' && *c <= L'9') || (*c >= L'A' && *c <= L'Z') || (*c >= L'a' && *c <= L'z');
            word += static_cast<char>(*c);
        }
        while (*c == L' ') ++c;
        const bool name = lost && !letter;
        if (name && wasName) {
            plain += word;  // its full stop
        } else if (name || !word.empty()) {
            if (!plain.empty()) plain += ' ';
            plain += name ? (plain.empty() ? "A player" : "a player") + word : word;
        }
        wasName = name;
    }
    return plain;
}

// Splits `text` at its spaces into lines no wider than `room`; the last of `most` lines takes what is left. A word that is
// too wide alone gets a line of its own. measure(text) says how wide a line is.
template <typename Measure>
std::vector<std::string> Lines(const std::string& text, float room, std::size_t most, Measure measure) {
    std::vector<std::string> lines;
    std::string line;
    for (std::size_t at = 0; at < text.size();) {
        const std::size_t space = text.find(' ', at);
        const std::string word = text.substr(at, space == std::string::npos ? space : space - at);
        at = space == std::string::npos ? text.size() : space + 1;
        if (word.empty()) continue;
        const std::string longer = line.empty() ? word : line + " " + word;
        if (!line.empty() && lines.size() + 1 < most && measure(longer) > room) {
            lines.push_back(line);
            line = word;
        } else {
            line = longer;
        }
    }
    if (!line.empty()) lines.push_back(line);
    return lines;
}

// The game draws several 2D lists a frame, a menu's after the field's; what has to stand over all of them goes behind the
// last one. How many there are shows only when the frame is over, so the frame before says it.
class LastList {
  public:
    // One list of frame `frame` was drawn. True once a frame: behind the last one.
    bool Drawn(unsigned frame) {
        if (frame != frame_) {
            before_ = lists_;
            lists_ = 0;
            frame_ = frame;
        }
        return ++lists_ == (before_ > 0 ? before_ : 1);
    }

  private:
    unsigned frame_ = 0;
    int lists_ = 0, before_ = 0;
};

}  // namespace kh2coop::notice_rules
