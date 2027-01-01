// Entity identity: the identity of a host enemy as the friend binds it, with no guessing from the
// spawn spot. Pure rules, no game access.
//
// origin 0 = the entity came from a spawn record: serial is the record's serial (equal on both PCs, the room file is
// the same) and groupEntry the number of the group that holds the record. origin 1 = the host's game or script made it:
// serial is the host's per-room net key. roomInstance is the host's load counter of the room (WorldHeader::roomInst) and
// is never compared with anything local, except by ClaimTargetsRoom on the host.
#pragma once
#include <cstdint>

namespace kh2coop::entity_id {

constexpr std::uint32_t kEntityMadeTag = 0x3032484B;  // "KH20": avatar_link.cpp kRxEntityMade, the tag of EntityMadeMsg
constexpr std::uint8_t kGroupEntryUnknown = 0xFF;     // the record's group could not be found

#pragma pack(push, 1)
struct EntityNetId {
    std::uint32_t roomInstance;
    std::uint16_t serial;
    std::uint8_t groupEntry;
    std::uint8_t origin;
};
// The host's record of an entity its factory or a script made (kRxEntityMade, avatar_link.cpp): the friend makes the
// entity from it when nothing of its own can bind. creator.serial == 0 means no creator.
struct EntityMadeMsg {
    std::uint32_t tag;
    std::uint16_t version;
    std::uint32_t build;
    EntityNetId id;
    EntityNetId creator;
    std::uint32_t objectId;
    float xyz[3];
    float yaw;
    std::int32_t arg[2];  // the two numbers a script gives what it makes: which helper this one is
};
#pragma pack(pop)
static_assert(sizeof(EntityNetId) == 8, "EntityNetId layout");
static_assert(sizeof(EntityMadeMsg) == 54, "EntityMadeMsg layout");

inline bool Same(const EntityNetId& a, const EntityNetId& b) {
    return a.roomInstance == b.roomInstance && a.serial == b.serial && a.groupEntry == b.groupEntry && a.origin == b.origin;
}

// The group number of a record is only a tiebreak: either PC may fail to read it (kGroupEntryUnknown), and an unknown group
// on either side matches any group. The model (object) and the serial must still agree exactly. One compare for the bind
// (BindsExactly) and the record search (spawn_sync.cpp LocateRecord).
inline bool RecordIdMatches(std::uint32_t objA, std::uint16_t serialA, std::uint8_t groupA, std::uint32_t objB, std::uint16_t serialB,
                            std::uint8_t groupB) {
    return objA == objB && serialA == serialB &&
           (groupA == kGroupEntryUnknown || groupB == kGroupEntryUnknown || groupA == groupB);
}

// A local copy binds to a host enemy only when the host's id is a spawn-record one and the record's serial, its group
// (an unknown group on either side matches) and the object all agree. An origin-1 id never binds by serial (its serial is a net key, not a record number).
inline bool BindsExactly(const EntityNetId& host, std::uint32_t hostObjectId, std::uint16_t localSerial,
                         std::uint8_t localGroupEntry, std::uint32_t localObjectId) {
    return host.origin == 0 && host.serial != 0 &&
           RecordIdMatches(hostObjectId, host.serial, host.groupEntry, localObjectId, localSerial, localGroupEntry);
}

// Which of our free, living copies a friend ties to a host enemy, or -1: the copy we made for that very object (the last
// one wins), else the first of the same spawn record, else a rider our own script put on its maker. Position plays no part, so a moved spawn point cannot break a tie and
// two enemies of one kind cannot be swapped. usable(k) is asked only about copies that match.
struct Copy {
    std::uint32_t objectId;
    std::uint16_t serial;
    std::uint8_t groupEntry;
    bool taken;        // already tied to a host enemy, or being killed
    bool madeForHost;  // made here for this host object
    bool onItsMaker = false;  // our own script made it and it rides our body of the host's maker (story_helper::RidesItsMaker)
};
template <class CopyAt, class Usable>
inline int PickCopy(const EntityNetId& host, std::uint32_t hostObjectId, int copies, CopyAt copyAt, Usable usable) {
    int pick = -1;
    for (int k = 0; k < copies; ++k) {
        const Copy c = copyAt(k);
        if (!c.taken && c.madeForHost && c.objectId == hostObjectId && usable(k)) pick = k;
    }
    for (int k = 0; pick < 0 && k < copies; ++k) {
        const Copy c = copyAt(k);
        if (!c.taken && BindsExactly(host, hostObjectId, c.serial, c.groupEntry, c.objectId) && usable(k)) pick = k;
    }
    for (int k = 0; pick < 0 && host.origin == 1 && k < copies; ++k) {
        const Copy c = copyAt(k);
        if (!c.taken && c.onItsMaker && c.objectId == hostObjectId && usable(k)) pick = k;
    }
    return pick;
}

// True when entry b is a newer listing of the enemy entry a stands for: the host respawned it and still lists the old one.
// The old one must not take our copy (it is removed with it a moment later).
inline bool Superseded(const EntityNetId& a, std::uint32_t lastSeqA, const EntityNetId& b, std::uint32_t lastSeqB) {
    return a.serial != 0 && Same(a, b) && lastSeqB > lastSeqA;
}

enum class NoBind : std::uint8_t { MakeFromSpawnRecord, MakeFromHostRecord, Desync };

// What to do with a host enemy no local copy binds to. Never a guess: no record to make it from is a desync line.
inline NoBind NoBindAction(const EntityNetId& host, bool haveSpawnRecord, bool haveEntityMade) {
    if (host.origin == 0 && haveSpawnRecord) return NoBind::MakeFromSpawnRecord;
    if (host.origin == 1 && haveEntityMade) return NoBind::MakeFromHostRecord;
    return NoBind::Desync;
}

// How long a friend waits before it builds an object the host's game or script made (origin 1): one of our own may
// appear and take its place. Only some kinds ever do (a room's own script, the Twin Lords' fire and ice); a wait for
// the others only shows them late (Luxord's cards, Demyx's dancers, the 1000 Heartless). So each kind waits until it
// was built twice with none of ours, and one of which ours was ever tied to the host's always waits. One our game
// only makes for itself doesn't count (the cars that fall in Timeless River's fire window, each game its own at
// random places: ours are parked out of sight, the host's are built).
constexpr std::uint32_t kOwnCopyWait = 30;   // frames
constexpr std::uint32_t kKnownKindWait = 2;  // frames: a free one of ours is still tied first
// The Lingering Will's arrow flies for less than kOwnCopyWait, and our own one never takes its place: the first two of a
// session were gone again before they were built.
constexpr std::uint32_t kWillShot = 0x9FD;
class MadeKinds {
public:
    std::uint32_t WaitFrames(std::uint32_t objectId) const {
        if (objectId == kWillShot) return kKnownKindWait;
        for (const Kind& k : kinds_)
            if (k.objectId == objectId && objectId) return !k.ownTied && k.built >= 2 ? kKnownKindWait : kOwnCopyWait;
        return kOwnCopyWait;
    }
    // We built one for the host.
    void Built(std::uint32_t objectId) {
        Kind& k = Of(objectId);
        if (k.built < 0xFF) ++k.built;
    }
    // One our own game made was tied to the host's; true the first time.
    bool OwnTied(std::uint32_t objectId) {
        Kind& k = Of(objectId);
        const bool first = !k.ownTied;
        k.ownTied = true;
        return first;
    }

private:
    struct Kind {
        std::uint32_t objectId;
        std::uint8_t built;
        bool ownTied;
    };
    Kind& Of(std::uint32_t objectId) {
        for (Kind& k : kinds_)
            if (k.objectId == objectId) return k;
        Kind& k = kinds_[next_++ % kKinds];  // the oldest one is learned anew
        k = {objectId, 0, false};
        return k;
    }
    static constexpr std::uint32_t kKinds = 64;
    Kind kinds_[kKinds] = {};
    std::uint32_t next_ = 0;
};

// A list of enemies, oldest first, is full: the place to give up. The oldest of one that is gone; only when all of them still
// live, the oldest. (The 1000 Heartless makes 200 in two seconds and throws most away: going by age alone dropped a living one.)
template <class Lives>
int PlaceToGiveUp(int count, const Lives& lives) {
    for (int i = 0; i < count; ++i)
        if (!lives(i)) return i;
    return 0;
}

// The host's check of a claim: it was made for this load of the room (a claim from before a Continue reload is not).
inline bool ClaimTargetsRoom(const EntityNetId& claim, std::uint32_t hostRoomInstance) {
    return claim.roomInstance == hostRoomInstance;
}

}  // namespace kh2coop::entity_id
