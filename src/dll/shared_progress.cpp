// Local story co-op: allowlisted story bytes, native EXP/boss rewards, copied
// earned items/munny. Equipment, quickbars, shortcuts, purchases and spending
// remain local. No whole-save or character-record overwrite.
// Pinned Steam executable: 9002b2de...5849ed. Native research in local notes.
// Reward ledger is session-local: coordinated save/reload is NOT implemented.
#include "shared_progress.hpp"
#include "party_menu.hpp"
#include "avatar_link.hpp"
#include "party_link.hpp"
#include "common.hpp"
#include <windows.h>
#include <intrin.h>
#include <array>
#include <vector>
#include <cstring>
#include <algorithm>

namespace kh2coop {
namespace {
constexpr unsigned kMagic = 0x7032484B; // KH2p
constexpr std::uintptr_t kSave = 0x9A98B0;
struct Range { unsigned offset, length; };
constexpr Range kRanges[]{{0x10,0x1C80},{0x1C90,0x260},{0x22F8,0x98},{0x23AC,0x34}};
constexpr unsigned kBytes = 8108, kChunk = 1024, kParts = (kBytes+kChunk-1)/kChunk;
enum : unsigned char { Snapshot=1, Reward=2, Ack=3, Claim=4 };
enum : unsigned char { Item=1, Munny=2, Bonus=3, Exp=4 };
#pragma pack(push,1)
struct Header {
    unsigned magic; unsigned short version; unsigned build;
    unsigned long long session; unsigned char type;
};
struct State {
    Header h; unsigned revision, through, exp, hash;
    unsigned char difficulty, growth, part;
    unsigned char bytes[kChunk];
};
struct Event { Header h; unsigned seq; unsigned char kind; int a, b; };
struct Receipt { Header h; unsigned seq; };
struct Chest { Header h; unsigned short id; unsigned char world, room; };
#pragma pack(pop)
static_assert(sizeof(State)<1200);
bool g_on=false, g_host=false, g_active=false, g_overflow=false;
bool g_itemGuardReady=false;
unsigned g_depth=0, g_tick=0, g_seq=0, g_ack=0, g_applied=0, g_revision=0;
unsigned g_ackByPlayer[kPartyPlayerCount]{};
unsigned long long g_session=0;
std::vector<Event> g_log;
std::vector<Event> g_deferredItems;
std::array<Event,128> g_pending{};
std::vector<Chest> g_claims;
std::array<unsigned char,kBytes> g_story{}, g_assembly{};
State g_target{}, g_incoming{};
unsigned g_parts=0, g_lastAppliedRevision=0;
bool g_haveStory=false;
using ExpFn=int(__fastcall*)(int);
using ItemFn=int(__fastcall*)(int,int,unsigned char);
using MunnyFn=int(__fastcall*)(int);
using BonusFn=void(__fastcall*)(unsigned);
using TreasureFn=unsigned(__fastcall*)(const void*);
ExpFn g_exp=nullptr; ItemFn g_item=nullptr; MunnyFn g_munny=nullptr;
BonusFn g_bonus=nullptr; TreasureFn g_treasure=nullptr;
template<class T> T Read(std::uintptr_t rva) { return *reinterpret_cast<const T*>(GameBase()+rva); }
unsigned char* Save() { return reinterpret_cast<unsigned char*>(GameBase()+kSave); }
struct KeepShortcuts {
    bool keep;
    unsigned char values[8]{};
    explicit KeepShortcuts(bool enabled=true):keep(enabled) {
        if(keep) std::memcpy(values,Save()+0x36F8,sizeof(values));
    }
    ~KeepShortcuts() {
        if(keep) std::memcpy(Save()+0x36F8,values,sizeof(values));
    }
};
bool SaveReady() { return Read<unsigned>(kSave)==0x4A32484B && Read<unsigned char>(0x717008)<19; }
bool FieldReady() {
    return SaveReady() && Read<unsigned char>(0x9BA8D0)!=0 && Read<std::uintptr_t>(0x2A171C8)!=0;
}
Header Head(unsigned char type) { return {kMagic,1,NetLinkBuild(),g_session,type}; }
unsigned Hash(const unsigned char* p,unsigned n) {
    unsigned h=2166136261u; while(n--) h=(h^*p++)*16777619u; return h;
}
bool ChestDone(unsigned flag) {
    return flag>0 && flag<=411 && (Save()[0x23AC+flag/8] & (1u<<(flag%8)));
}
bool ValidBonus(unsigned id) {
    auto table=Read<std::uintptr_t>(0x2AE58F8);
    if(!table || id>=256) return false;
    unsigned count=*reinterpret_cast<const unsigned*>(table+4);
    if(count>1024) return false;
    for(unsigned i=0;i<count;++i)
        if(*reinterpret_cast<const unsigned char*>(table+8+i*16)==id) return true;
    return false;
}
unsigned char Mask(unsigned offset) {
    if(offset==0x23AC) return 0xFE;
    if(offset==0x23DF) return 0x0F;
    return 0xFF;
}
void Queue(unsigned char kind,int a,int b=0) {
    if(!g_on || !g_host || g_depth || g_overflow) return;
    if(g_log.size()>=4096) {
        g_overflow=true;
        LogLine("shared progress: STOPPED reward queue full; restart both copies from aligned saves");
        return;
    }
    Event e{Head(Reward),++g_seq,kind,a,b};
    g_log.push_back(e);
    LogLine("shared progress: host reward #%u kind %u values %d/%d",e.seq,kind,a,b);
}
bool EarnedItem(std::uintptr_t caller) {
    // Exact return addresses of verified world grants. Excludes item-slot,
    // party/equipment returns, shops, synthesis, and debug item menus.
    return caller==0x3A1C1B || caller==0x3F87EC || caller==0x41E8B6;
}
int __fastcall HookItem(int id,int recipient,unsigned char equip) {
    auto caller=reinterpret_cast<std::uintptr_t>(_ReturnAddress())-GameBase();
    if(PartyMenuBlockLocalInventory(caller,static_cast<unsigned>(id)))return 0;
    bool earned=g_on && !g_depth && EarnedItem(caller);
    if(earned && !g_host) return 1; // scripted success; host supplies the grant
    // Native itemGet can auto-fill a shortcut even for recipient=stock.
    // Keep personal assignments, including intentionally empty slots.
    KeepShortcuts keep(g_on && (earned || g_depth));
    int result=g_item(id,recipient,equip);
    if(earned && result) Queue(Item,id,recipient);
    return result;
}
int __fastcall HookMunny(int amount) {
    auto caller=reinterpret_cast<std::uintptr_t>(_ReturnAddress())-GameBase();
    bool earned=g_on && !g_depth && amount>0 && (caller==0x3DCB10 || caller==0x4311F0);
    if(earned && !g_host) return Read<int>(kSave+0x2440);
    int result=g_munny(amount);
    if(earned) Queue(Munny,amount);
    return result;
}
int __fastcall HookExp(int amount) {
    if(!g_on || g_depth) return g_exp(amount);
    if(!g_host) {
        // Preserve the native caller's return (remaining EXP), without adding
        // this copy's duplicate enemy EXP. Zero cannot decrease levels.
        ++g_depth; int result=g_exp(0); --g_depth; return result;
    }
    ++g_depth; int result=g_exp(amount); --g_depth;
    if(amount>0) Queue(Exp,Read<int>(kSave+0x36E0));
    return result;
}
void __fastcall HookBonus(unsigned id) {
    if(!g_on || g_depth) { g_bonus(id); return; }
    if(!g_host) return;
    if(id>=256) { g_bonus(id); return; }
    auto before=Save()[0x3704+id/8];
    ++g_depth; g_bonus(id); --g_depth;
    if(!(before&(1u<<(id%8)))) Queue(Bonus,static_cast<int>(id));
}
unsigned __fastcall HookTreasure(const void* row) {
    if(!g_on || g_host || !row) return g_treasure(row);
    const auto* p=static_cast<const unsigned char*>(row);
    unsigned short id=0,flag=0;
    std::memcpy(&id,p,2); std::memcpy(&flag,p+10,2);
    // Native function still builds the local popup and chest flag; HookItem
    // suppresses its grant. Send an id, never the native table pointer.
    unsigned result=g_treasure(row);
    if(flag>0 && flag<=411 && g_claims.size()<128 &&
       std::none_of(g_claims.begin(),g_claims.end(),[id](const Chest& c){return c.id==id;})) {
        g_claims.push_back({Head(Claim),id,Read<unsigned char>(0x717008),Read<unsigned char>(0x717009)});
    }
    return result;
}
bool ApplyExp(unsigned value) {
    unsigned current=Read<unsigned>(kSave+0x36E0);
    if(value>9999999 || current>value) {
        static bool warned=false;
        if(!warned) LogLine("shared progress: EXP rollback refused; load aligned saves on both players");
        warned=true; return false;
    }
    if(value!=current) {
        KeepShortcuts keep;
        ++g_depth; g_exp(static_cast<int>(value-current)); --g_depth;
        LogLine("shared progress: guest EXP %u -> %u",current,value);
    }
    return true;
}
bool Apply(const Event& e) {
    if(e.kind==Exp) return e.a>=0 && ApplyExp(static_cast<unsigned>(e.a));
    KeepShortcuts keep;
    ++g_depth;
    if(e.kind==Item) {
        // Consumables go to personal stock, not into this player's command
        // slots. Ability rewards retain the native recipient, auto-equip OFF.
        using ItemRowFn=const unsigned char*(__fastcall*)(int);
        auto row=reinterpret_cast<ItemRowFn>(GameBase()+0x3E39A0)(e.a);
        if(!row) { --g_depth; return false; }
        int recipient=row[2]==0x13 ? e.b : 100;
        int success=g_item(e.a,recipient,0);
        if(!success) {
            if(g_deferredItems.size()>=1024) { --g_depth; return false; }
            g_deferredItems.push_back(e);
            LogLine("shared progress: reward #%u item %d waiting for inventory space",e.seq,e.a);
        } else LogLine("shared progress: copied item %d to %d",e.a,recipient);
    } else if(e.kind==Munny) g_munny(e.a);
    else if(e.kind==Bonus) {
        if(!ValidBonus(static_cast<unsigned>(e.a))) { --g_depth; return false; }
        g_bonus(static_cast<unsigned>(e.a));
    }
    else { --g_depth; return false; }
    --g_depth;
    return true;
}
void Drain() {
    if(g_host || !FieldReady() || Read<unsigned char>(0x7435D0)!=0xFF) return;
    for(unsigned i=0;i<128;++i) {
        auto& e=g_pending[(g_applied+1)%128];
        if(e.seq!=g_applied+1 || !Apply(e)) break;
        g_applied=e.seq; e={};
        LogLine("shared progress: applied reward #%u",g_applied);
    }
}
void SendState() {
    if(!SaveReady()) return;
    unsigned at=0;
    for(auto r:kRanges) { std::memcpy(g_story.data()+at,Save()+r.offset,r.length); at+=r.length; }
    State p{}; p.h=Head(Snapshot); p.revision=++g_revision; p.through=g_seq;
    p.exp=Read<unsigned>(kSave+0x36E0); p.hash=Hash(g_story.data(),kBytes);
    p.difficulty=Save()[0x2498]; p.growth=Save()[0x24F0+0xE];
    for(unsigned part=0;part<kParts;++part) {
        p.part=static_cast<unsigned char>(part);
        std::memset(p.bytes,0,sizeof(p.bytes));
        unsigned size=std::min(kChunk,kBytes-part*kChunk);
        std::memcpy(p.bytes,g_story.data()+part*kChunk,size);
        NetLinkSendRaw(&p,sizeof(p));
    }
}
void Reset() {
    g_log.clear(); g_deferredItems.clear(); g_claims.clear(); g_pending={}; g_seq=g_ack=g_applied=g_tick=0;
    std::memset(g_ackByPlayer,0,sizeof(g_ackByPlayer));
    g_parts=g_revision=g_lastAppliedRevision=0; g_haveStory=false; g_incoming={}; g_target={};
    g_overflow=false;
    g_session=g_host ? (GetTickCount64()<<16)^GetCurrentProcessId() : 0;
}
}

void SharedProgressOnHostRestart() {
    if(!g_on || g_host) return;
    // Latched from the host's first packet: every packet of its new session was ignored. Waiting items and claims stay ours.
    g_session=0; g_applied=0; g_pending={}; g_parts=g_lastAppliedRevision=0; g_haveStory=false; g_incoming={}; g_target={};
}

void SharedProgressSetRole(bool host) {
    if(!g_on) return;
    g_host=host;
    Reset(); // queues, receipts and the session id (the host makes a new one, a friend waits for it)
    g_active=false;
}

void SharedProgressInit(bool host) {
    const bool shared=SettingInt("KH2COOP_SHARED_PROGRESS",0)==1;
    if(!shared)return;
    if(SettingInt("KH2COOP_SAVE_GUARD",0)!=1) {
        LogLine("shared progress: OFF (requires forced isolated save guard)"); return;
    }
    constexpr unsigned char common[]{0x48,0x89,0x5C,0x24,0x08,0x48,0x89,0x6C,0x24,0x10};
    constexpr unsigned char money[]{0x48,0x89,0x5C,0x24,0x08,0x57,0x48,0x83,0xEC,0x20};
    constexpr unsigned char bonus[]{0x48,0x89,0x5C,0x24,0x10,0x56,0x48,0x83,0xEC,0x20};
    g_itemGuardReady=InstallHook(0x3C3F00,common,sizeof(common),(void*)HookItem,(void**)&g_item,"party inventory guard / earned items");
    bool ok=InstallHook(0x3ECF30,common,sizeof(common),(void*)HookExp,(void**)&g_exp,"shared EXP");
    ok=g_itemGuardReady && ok;
    ok=InstallHook(0x302470,money,sizeof(money),(void*)HookMunny,(void**)&g_munny,"copied earned munny") && ok;
    ok=InstallHook(0x3EDCA0,bonus,sizeof(bonus),(void*)HookBonus,(void**)&g_bonus,"shared boss bonus") && ok;
    ok=InstallHook(0x3A1B60,common,sizeof(common),(void*)HookTreasure,(void**)&g_treasure,"guest chest claim") && ok;
    g_on=ok;
    LogLine("shared progress: %s; personal loadouts/shortcuts/spending preserved; session ledger only",ok?"on":"OFF (hook mismatch)");
    SharedProgressSetRole(host);
}
void SharedProgressInactive() {
    if(g_active) { Reset(); g_active=false; }
}
void SharedProgressBeforeTransition() {
    if(!g_on || g_host || !g_haveStory || g_target.through>g_applied || !SaveReady()) return;
    unsigned at=0,changed=0;
    for(auto r:kRanges) for(unsigned i=0;i<r.length;++i) {
        unsigned char mask=Mask(r.offset+i);
        unsigned char value=(Save()[r.offset+i]&~mask)|(g_story[at++]&mask);
        if(value!=Save()[r.offset+i]) { Save()[r.offset+i]=value; ++changed; }
    }
    if(g_lastAppliedRevision!=g_target.revision && changed)
        LogLine("shared progress: story revision %u applied %u bytes at room boundary",g_target.revision,changed);
    g_lastAppliedRevision=g_target.revision;
}
void SharedProgressOnPacket(const char* data,int size) {
    if(!g_on || !CoopOn() || size<static_cast<int>(sizeof(Header))) return;
    if(NetLinkPlayerCount()>=3 && !g_host && NetLinkReceivePlayerId()!=0) return;
    Header h{}; std::memcpy(&h,data,sizeof(h));
    if(h.magic!=kMagic || h.version!=1 || h.build!=NetLinkBuild() || !h.session) return;
    if(h.type==Snapshot && !g_host && size==sizeof(State)) {
        State p{}; std::memcpy(&p,data,sizeof(p));
        if(p.part>=kParts || p.exp>9999999 || p.difficulty>3) return;
        if(!g_session) { g_session=h.session; LogLine("shared progress: guest session %llu",g_session); }
        if(h.session!=g_session || p.revision<=g_target.revision) return;
        if(p.revision<g_incoming.revision) return;
        if(p.revision!=g_incoming.revision) { g_parts=0; g_incoming=p; }
        if(p.hash!=g_incoming.hash || p.through!=g_incoming.through || p.exp!=g_incoming.exp ||
           p.difficulty!=g_incoming.difficulty || p.growth!=g_incoming.growth) return;
        std::memcpy(g_assembly.data()+p.part*kChunk,p.bytes,std::min(kChunk,kBytes-p.part*kChunk));
        g_parts|=1u<<p.part;
        if(g_parts==(1u<<kParts)-1 && Hash(g_assembly.data(),kBytes)==p.hash) {
            g_story=g_assembly; g_target=p; g_haveStory=true;
        }
        return;
    }
    if(h.session!=g_session) return;
    if(h.type==Reward && !g_host && size==sizeof(Event)) {
        Event e{}; std::memcpy(&e,data,sizeof(e));
        if(e.seq<=g_applied || e.seq-g_applied>128) return;
        if((e.kind==Item && (e.a<=0 || e.a>65535 || e.b<0 || (e.b>14 && e.b!=100))) ||
           (e.kind==Munny && (e.a<1 || e.a>999999)) ||
           (e.kind==Bonus && (e.a<0 || e.a>=256)) ||
           (e.kind==Exp && (e.a<0 || e.a>9999999)) || e.kind<1 || e.kind>4) return;
        g_pending[e.seq%128]=e;
    } else if(h.type==Ack && g_host && size==sizeof(Receipt)) {
        Receipt a{}; std::memcpy(&a,data,sizeof(a));
        if(NetLinkPlayerCount()>=3) {
            const unsigned sender=NetLinkReceivePlayerId();
            if(sender==0 || sender>=NetLinkPlayerCount() || sender>=kPartyPlayerCount || a.seq>g_seq || a.seq<=g_ackByPlayer[sender]) return;
            g_ackByPlayer[sender]=a.seq;
            // The floor of the players in the party: a place nobody took never acknowledges, nor does a friend who left (with one
            // empty place the floor would stay at 0 and nothing past the 16th event would ever be sent).
            const unsigned here=NetLinkPartyMask();
            unsigned floor=~0u;
            for(unsigned player=1;player<NetLinkPlayerCount() && player<kPartyPlayerCount;++player)
                if(!here || ((here>>player)&1u)) floor=std::min(floor,g_ackByPlayer[player]);
            if(floor!=~0u && floor>g_seq) floor=g_seq;
            if(floor!=~0u && floor>g_ack) {
                g_ack=floor;
                g_log.erase(g_log.begin(),std::find_if(g_log.begin(),g_log.end(),[](const Event& e){return e.seq>g_ack;}));
                LogLine("shared progress: party receipt floor advanced to #%u (P%u acknowledged #%u)",g_ack,sender+1,a.seq);
            }
        } else if(a.seq>g_ack && a.seq<=g_seq) {
            g_ack=a.seq;
            g_log.erase(g_log.begin(),std::find_if(g_log.begin(),g_log.end(),[](const Event& e){return e.seq>g_ack;}));
        }
    } else if(h.type==Claim && g_host && size==sizeof(Chest) && FieldReady()) {
        Chest c{}; std::memcpy(&c,data,sizeof(c));
        if(c.world!=Read<unsigned char>(0x717008) || c.room!=Read<unsigned char>(0x717009)) return;
        using Find=const unsigned char*(__fastcall*)(unsigned);
        auto row=reinterpret_cast<Find>(GameBase()+0x3A1A60)(c.id);
        if(!row) return;
        unsigned short flag=0; std::memcpy(&flag,row+10,2);
        if(flag>0 && flag<=411 && !ChestDone(flag)) {
            g_treasure(row);
            LogLine("shared progress: host accepted guest chest %u",c.id);
        }
    }
}
void SharedProgressFrame() {
    if(!g_on) return;
    g_active=true; ++g_tick;
    if(g_host) {
        if(g_tick%30==1) SendState();
        if(g_tick%6==0) for(const auto& e:g_log) {
            if(e.seq>g_ack+16) break;
            NetLinkSendRaw(&e,sizeof(e));
        }
        return;
    }
    if(g_session && FieldReady() && g_haveStory) {
        if(g_tick%120==0 && Read<unsigned char>(0x7435D0)==0xFF && !g_deferredItems.empty()) {
            KeepShortcuts keep;
            ++g_depth;
            for(auto it=g_deferredItems.begin();it!=g_deferredItems.end();) {
                using ItemRowFn=const unsigned char*(__fastcall*)(int);
                auto row=reinterpret_cast<ItemRowFn>(GameBase()+0x3E39A0)(it->a);
                int recipient=row && row[2]==0x13 ? it->b : 100;
                if(row && g_item(it->a,recipient,0)) {
                    LogLine("shared progress: pending reward #%u delivered",it->seq);
                    it=g_deferredItems.erase(it);
                } else ++it;
            }
            --g_depth;
        }
        if(g_target.difficulty!=Save()[0x2498]) {
            if(g_tick%300==0) LogLine("shared progress: waiting for matching difficulty");
            return;
        }
        Drain();
        if(g_applied==g_target.through && Read<unsigned char>(0x7435D0)==0xFF) ApplyExp(g_target.exp);
    }
    if(g_haveStory && SaveReady() && Read<unsigned char>(0x9BA8D0)==0) SharedProgressBeforeTransition();
    if(g_session && g_tick%6==0) {
        Receipt a{Head(Ack),g_applied}; NetLinkSendRaw(&a,sizeof(a));
        for(auto& c:g_claims) { c.h=Head(Claim); NetLinkSendRaw(&c,sizeof(c)); }
    }
    // Clear claims only after the corresponding host chest bit arrived in a
    // complete snapshot, not because the guest optimistically set its own bit.
    if(g_haveStory && FieldReady()) g_claims.erase(std::remove_if(g_claims.begin(),g_claims.end(),[](const Chest& c){
        using Find=const unsigned char*(__fastcall*)(unsigned);
        auto row=reinterpret_cast<Find>(GameBase()+0x3A1A60)(c.id);
        if(!row) return false;
        unsigned short flag=0; std::memcpy(&flag,row+10,2);
        constexpr unsigned chestAt=0x1C80+0x260+0x98;
        return flag>0 && flag<=411 && (g_story[chestAt+flag/8]&(1u<<(flag%8)));
    }),g_claims.end());
}
void SharedProgressDebug(int operation,int value) {
    if(!g_on || !FieldReady() || value<0) return;
    if(operation==25 && value>0 && value<=65535) {
        using FindItem=const void*(__fastcall*)(int);
        if(!reinterpret_cast<FindItem>(GameBase()+0x3E39A0)(value)) return;
        KeepShortcuts keep; ++g_depth;
        unsigned count=0;
        while(count<128 && g_item(value,100,0)) ++count;
        --g_depth;
        LogLine("shared progress: diagnostic filled personal item %d (%u grants)",value,count);
    }
    if(operation==21 && value<=10000) HookExp(value);
    if(operation==22 && value>0 && value<=65535) {
        using FindItem=const void*(__fastcall*)(int);
        if(!reinterpret_cast<FindItem>(GameBase()+0x3E39A0)(value)) return;
        // Real itemGet trap ABI: two 8-byte VM values. This exercises the
        // verified native call site, including guest duplicate suppression.
        int args[4]{value,0,100,0};
        using Trap=void(__fastcall*)(void*);
        reinterpret_cast<Trap>(GameBase()+0x41E8A0)(args);
    }
    if(operation==23 && value<=10000) {
        int args[2]{value,0};
        using Trap=void(__fastcall*)(void*);
        reinterpret_cast<Trap>(GameBase()+0x4311E0)(args);
    }
    if(operation==24 && value>0 && value<=65535) {
        // Personal stock removal: a targeted duplicate/spending regression.
        using Remove=void(__fastcall*)(int,int);
        reinterpret_cast<Remove>(GameBase()+0x3C4A40)(value,1);
    }
}
}
