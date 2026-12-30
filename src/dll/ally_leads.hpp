#pragma once

// Donald and Goofy follow any player of the party, not only the host (ally_leads_rules.hpp says whom).

#include <cstddef>
#include <cstdint>

namespace kh2coop {

void AllyLeadsInit();
void AllyLeadsFrame();                              // once a frame, in the host's game
bool AllyLeadsAway(std::uintptr_t ally);            // it goes with a friend now, not with our own Sora

// While it lives, the allies' code finds `ally`'s own leader, and the way that one walked, where the game keeps our Sora.
class AllyLeadScope {
public:
    explicit AllyLeadScope(std::uintptr_t ally);
    ~AllyLeadScope();
    AllyLeadScope(const AllyLeadScope&) = delete;
    AllyLeadScope& operator=(const AllyLeadScope&) = delete;

private:
    bool on_ = false;
};

}  // namespace kh2coop
