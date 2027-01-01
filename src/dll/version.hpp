#pragma once
// The version a player sees (CO-OP CONFIG at the title), so that two friends can tell who has the older one.

namespace kh2coop {

#ifdef KH2COOP_BETA
inline constexpr char kModVersion[] = "Beta 3.3";
#else
inline constexpr char kModVersion[] = "v2026.12.24";
#endif

}  // namespace kh2coop
