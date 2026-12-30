#pragma once
// A text that has to fit into a place: smaller first, then cut, with three dots. No game calls (tools/test_text_fit.cpp).

#include <cstddef>
#include <string>

namespace kh2coop::text_fit {

// The text's first letters and three dots. A letter of several bytes (UTF-8) stays whole.
inline std::string Shortened(const std::string& text, std::size_t letters) {
    std::size_t at = 0;
    for (; at < text.size(); ++at)
        if ((static_cast<unsigned char>(text[at]) & 0xC0) != 0x80 && letters-- == 0) break;
    while (at > 0 && text[at - 1] == ' ') --at;
    return text.substr(0, at) + "...";
}

inline std::size_t Letters(const std::string& text) {
    std::size_t n = 0;
    for (const char c : text) n += (static_cast<unsigned char>(c) & 0xC0) != 0x80;
    return n;
}

// make(text, size) builds it and says how wide it is. Down to the size `smallest`, then letter by letter from the whole text
// again (never from the last cut: its own dots would count as letters, and the loop might not end). The last one made is the
// one that stays, also when even one letter is too wide. room 0: as it is.
template <typename Make>
float Fit(const std::string& text, float room, int& size, int smallest, Make make) {
    float wide = make(text, size);
    if (room <= 0) return wide;
    while (wide > room && size > smallest) wide = make(text, --size);
    for (std::size_t n = Letters(text); wide > room && n-- > 1;) wide = make(Shortened(text, n), size);
    return wide;
}

}  // namespace kh2coop::text_fit
