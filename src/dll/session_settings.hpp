#pragma once
// Session settings: the host's WORLD settings are the session's. Rules: session_settings_rules.hpp.
// Wire: kRxSessionSettings ("KH2z"), reliable, host -> each member that advertised kCapSessionSettings.
#include <cstdint>

namespace kh2coop {

// Registers the caps-known hook (the host sends its set to a member the first time that member's capabilities are known).
void SessionSettingsInit();
// Host: sends the World and Bench keys this game set explicitly to one member (0-5; the two-player peer is member 0).
// Silent while that member's capabilities are unknown. Called from the caps-known hook and, as a fallback, at bind time.
void SessionSettingsSendTo(int memberId);
// Friend: the host's set (one part). Dropped from anyone but the host, from another build, or with another table hash.
void SessionSettingsOnPacket(const unsigned char* buf, int n);
// Back to our own settings (leave, host closed, a new session).
void SessionSettingsClear();
// The effective explicit WORLD set, as `KEY=value` lines.
void SessionSettingsLogEffective();
// The host's value for a key (by wire id) while a set is active.
bool SessionSettingsActive();
bool SessionSettingsHostValue(std::uint16_t index, int* value);

}  // namespace kh2coop
