#pragma once
// The number two games must share to play together, whatever version each of them is. It is changed by hand, and only when an
// older game could no longer follow a newer one: a packet with another layout or meaning, another default of a rule the host
// sets, a list both games count alike in another order. A fix, a new menu, new content or a new setting leaves it as it is, so
// a beta that is out keeps playing with newer full versions. tools/test_link_layout.py fails when something of that kind
// changed and the number did not.
#include <cstdint>

namespace kh2coop {

inline constexpr std::uint16_t kLinkNumber = 11;

// What every packet carries, and what the lobbies are found by.
inline constexpr std::uint32_t kLinkId = 0x4D580000u | kLinkNumber;  // "MX"

}  // namespace kh2coop
