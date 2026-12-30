// Online: PartyMenuInstallOnline puts the same virtual-row machinery on the online party, read-only. Each other
// player whose equipment came (party_gear.cpp, "KH2q") is one more member of the Items / Equipment picker: a private
// record (his 0x114-byte Sora record) and a private stat sheet built from it (exe+0x3C03F0 / exe+0x3C1D90, its handles
// detached from ours), so the equipment pages show his Keyblade, armor, accessories and abilities.
// Who may change it: the host may change everyone's equipment, a friend only his own. The host's game lists his stock
// for him and sends each Keyblade / armor / accessory change to his game (PartyGearRequestEdit), which applies it
// with his own stock and keeps it (own_gear.cpp); the private record shows it at once. In every other game his rows
// stay read-only: every change refused, his stock lists empty.
// The main pause page shows players first: the same rows feed its face cards and HP/MP blocks: you, the other players,
// then the companions while a card is free, four at most. The card builder (exe+0x306400) stops at three cards; while
// it runs for four rows its two limits (exe+0x30650B, exe+0x306532) say 4, and the card setter (exe+0x2FEB20) gets
// four smaller, evenly spaced cards. A remote player's card shows Sora's face and his live HP / MP (his avatar
// packets) on his private sheet.
#include "party_menu.hpp"
#include "party_gear.hpp"
#include "own_character.hpp"
#include "own_rules.hpp"
#include "puppet.hpp"
#include "character_skin.hpp"
#include "avatar_link.hpp"
#include "party_link.hpp"
#include "party_page_rules.hpp"
#include "shared_progress.hpp"
#include "stock_sync.hpp"
#include "common.hpp"
#include "diag_hud.hpp"
#include "model_heap_grow.hpp"
#include <windows.h>
#include <array>
#include <cmath>
#include <cstring>
#include <algorithm>
#include <intrin.h>
#include <cstdio>
#include "offsets.hpp"
#include "endless_void.hpp"
#include "session_cap_rules.hpp"

namespace kh2coop {
namespace {
// Verified on the pinned Steam executable (the research notes are kept outside the repo).
constexpr std::uintptr_t kAlloc=::kh2coop::offsets::kAlloc, kEncode=0x4AD240, kDecode=0x4AD270;
constexpr std::uintptr_t kSheetNew=0x3C03F0, kSheetBuild=0x3C1D90;
// Sheet builder reads Sora-specific state through record+1038..1043.
// Keep this tail private and zeroed rather than letting it reach another save.
constexpr std::size_t kRecordStorage=0x1100;
// Online: up to five other players, each with his own private record and sheet. The Items / Equipment picker and the
// main page show them all. The picker's remote places are 4..8 (stock selections 5..9): a remote row's stock list is
// Sora's (BuildItemList aliases his selection to 1) and his equipment comes from his record through our hooks, so the
// game's own meaning of selections 5..8 (a party place's equipped records) is never reached for him. The main page's
// card builder and HP / MP blocks never read a row's place (they read its face, name, object, type and sheet;
// exe+0x306400, exe+0x367B50).
bool online=false;
constexpr std::size_t kRemotes=5, kPickerRemotes=5;
bool mainPageRows=false;  // the rows are for the main page (MakeRows), not a picker
struct Remote {
    int player=-1;  // zero-based player id
    std::uintptr_t record=0, sheet=0;
    std::uint32_t handle=0, revision=0;
    bool built=false;
    std::uint8_t name[32]{};
    std::uint16_t forms[kGearForms]{};  // his Drive Forms' Keyblades (the host's change shows at once)
    // What he really wears, where the record and forms above may show a stand-in: a host's edit names these as `expected`.
    std::uint8_t his[kGearRecordSize]{};
    std::uint16_t hisForms[kGearForms]{};
};
Remote remotes[kRemotes]{};
// The private records live in our own memory for the whole session. Memory from the game's allocator (exe+0x152430)
// is freed by the game on a room change, so a record there would read as freed memory afterwards and every update
// would write into memory the game has handed to something else.
alignas(16) std::uint8_t remoteRecordMemory[kRemotes][kRecordStorage];
template<class T> T Fn(std::uintptr_t rva) {return reinterpret_cast<T>(GameBase()+rva);}
template<class T> T Read(const void* p, std::size_t off) {
    T v{}; std::memcpy(&v, static_cast<const std::uint8_t*>(p)+off,sizeof(v)); return v;
}
template<class T> void Write(void* p, std::size_t off, T v) {
    std::memcpy(static_cast<std::uint8_t*>(p)+off,&v,sizeof(v));
}
bool Readable(std::uintptr_t p,std::size_t n) {
    MEMORY_BASIC_INFORMATION m{};
    if(!p || VirtualQuery(reinterpret_cast<void*>(p),&m,sizeof(m))!=sizeof(m))return false;
    const auto end=reinterpret_cast<std::uintptr_t>(m.BaseAddress)+m.RegionSize;
    return m.State==MEM_COMMIT && !(m.Protect&(PAGE_NOACCESS|PAGE_GUARD)) && n<=end-p;
}
bool NativeBuildMatches() {
    constexpr std::uint8_t alloc[]{0x48,0x8b,0xd1,0x45,0x33,0xc0};
    constexpr std::uint8_t sheet[]{0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x74,0x24,0x10};
    return GameBase() && kh2coop::ExeCodeIs(kAlloc, alloc, sizeof(alloc))
        && kh2coop::ExeCodeIs(kSheetNew, sheet, sizeof(sheet));
}
}

// The encoded "Player N" name (the system message font: A=0x2E.., a=0x9A.., 0=0x90.., space 0x01).
void EncodeName(const char* text,std::uint8_t* out,std::size_t size){
    std::size_t n=0;
    for(;text[n] && n+1<size;++n){
        const char c=text[n];
        out[n]=c>='A' && c<='Z'?std::uint8_t(c-'A'+0x2e):c>='a' && c<='z'?std::uint8_t(c-'a'+0x9a):
            c>='0' && c<='9'?std::uint8_t(c-'0'+0x90):c=='-'?0x54:1;
    }
    out[n]=0;
}
// Our private sheets come from the game's own stat-sheet pool (exe+0x3C03F0); the game takes its sheets back and hands
// them out again (fights, room loads), so a sheet we made earlier may be someone else's by the time the pause menu
// shows it. The menu's HP / MP blocks read the record through the sheet's handle (+0x250): a sheet that no longer
// leads to our record makes the game read the level (+0xF) of a null record at exe+0x368BC5 and close. A sheet is
// still ours while it carries our marks (+0x250 / +0x26c our record's handle, +0x260 our 0x7FFF); one that doesn't is
// left alone (not ours to write or release) and a new one is made. Our handle is checked too: the game's handles are
// offsets from a small table of 32 MB bases that are reused as memory comes and goes.
bool SheetStillOurs(std::uintptr_t sheet,std::uint32_t handle){
    if(!sheet || !handle || !Readable(sheet,0x278))return false;
    const auto* s=reinterpret_cast<const void*>(sheet);
    return Read<std::uint32_t>(s,0x250)==handle && Read<std::uint32_t>(s,0x26c)==handle &&
           Read<std::int32_t>(s,0x260)==0x7fff;
}
// Before a sheet is used: false when it can't be (no handle for the record). The sheet is cleared when it isn't ours
// any more (the caller makes a new one).
bool CheckSheet(std::uintptr_t record,std::uint32_t& handle,std::uintptr_t& sheet,const char* whose){
    const auto decode=Fn<std::uintptr_t(__fastcall*)(std::uint32_t)>(kDecode);
    const bool handleOk=handle && decode(handle)==record;
    static int logs=0;
    if(sheet && (!handleOk || !SheetStillOurs(sheet,handle))){
        if(logs++<20)LogLine("party menu: %s's private sheet %p %s: a new one is made",whose,reinterpret_cast<void*>(sheet),
            handleOk?"was taken back by the game":"lost its record's handle");
        sheet=0;  // not released: the game owns it again
    }
    if(!handleOk){
        handle=Fn<std::uint32_t(__fastcall*)(std::uintptr_t)>(kEncode)(record);
        if(!handle || decode(handle)!=record){handle=0;return false;}
    }
    return true;
}

// One other player's private record and sheet, (re)built from his latest equipment. False: none to show.
bool PrepareRemote(Remote& r,int player){
    PartyGearView view{};
    if(!PartyGearOf(static_cast<unsigned>(player),view) || !NativeBuildMatches())return false;
    if(view.record[0x10]>8 || view.record[0x11]>8 || view.record[0x12]>8)return false;
    if(!r.record){
        const std::size_t slot=static_cast<std::size_t>(&r-remotes);
        if(slot>=kRemotes)return false;
        r.record=reinterpret_cast<std::uintptr_t>(remoteRecordMemory[slot]);
        r.handle=Fn<std::uint32_t(__fastcall*)(std::uintptr_t)>(kEncode)(r.record);
        if(!r.handle || Fn<std::uintptr_t(__fastcall*)(std::uint32_t)>(kDecode)(r.handle)!=r.record){r.record=0;r.handle=0;return false;}
        std::memset(reinterpret_cast<void*>(r.record),0,kRecordStorage);
    }
    char whose[16];std::snprintf(whose,sizeof(whose),"player %d",player+1);
    if(!CheckSheet(r.record,r.handle,r.sheet,whose))return false;
    if(!r.sheet){
        if(*reinterpret_cast<const int*>(GameBase()+0x2A23950)<1)return false;
        r.sheet=Fn<std::uintptr_t(__fastcall*)(int,int)>(kSheetNew)(14,0);
        if(!Readable(r.sheet,0x278)){r.sheet=0;return false;}
        auto* sheet=reinterpret_cast<void*>(r.sheet);
        Write(sheet,0x250,r.handle);Write(sheet,0x254,std::uint32_t{0});Write(sheet,0x268,std::uint32_t{0});
        Write(sheet,0x26c,r.handle);Write(sheet,0x260,std::int32_t{0x7fff});
        r.built=false;
        LogLine("party menu: a private sheet for player %d's equipment (record %p, sheet %p)",player+1,
            reinterpret_cast<void*>(r.record),reinterpret_cast<void*>(r.sheet));
    }
    if(!r.built || r.revision!=view.revision || r.player!=player){
        std::memcpy(reinterpret_cast<void*>(r.record),view.record,sizeof(view.record));
        std::memcpy(r.forms,view.formWeapons,sizeof(r.forms));
        std::memcpy(r.his,view.record,sizeof(r.his));
        std::memcpy(r.hisForms,view.formWeapons,sizeof(r.hisForms));
        session_cap::ShowableGear(reinterpret_cast<std::uint8_t*>(r.record),r.forms,kGearForms,kEndlessVoidStandIn,KeybladeItemUsable);
        Write(reinterpret_cast<void*>(r.sheet),0x260,std::int32_t{14});
        Fn<void(__fastcall*)(std::uintptr_t,std::uintptr_t)>(kSheetBuild)(r.sheet,r.record);
        Write(reinterpret_cast<void*>(r.sheet),0x260,std::int32_t{0x7fff});
        r.revision=view.revision;r.built=true;
    }
    r.player=player;
    char text[24];std::snprintf(text,sizeof(text),"Player %d",player+1);
    EncodeName(text,r.name,sizeof(r.name));
    return true;
}
// Online rows: our Sora, the other players (places 4, 5, 6), then the native companions.
std::size_t OnlineMembers(const void* nativeRoster,PartyMenuMember* out,std::size_t capacity){
    if(!nativeRoster || !out || !capacity || !Readable(reinterpret_cast<std::uintptr_t>(nativeRoster),0x90))return 0;
    const int count=Read<int>(nativeRoster,0);
    if(count<1 || count>4)return 0;
    std::array<PartyMenuMember,10> rows{};  // you, up to five other players, the native companions
    std::size_t n=0;
    std::memcpy(rows[n].row,static_cast<const std::uint8_t*>(nativeRoster)+8,0x20);
    rows[n].player=static_cast<std::uint8_t>(NetLinkPlayerId()+1);rows[n++].remote=false;
    std::size_t k=0;
    const unsigned players=NetLinkPlayerCount()<2?2:NetLinkPlayerCount();
    // The main page (kRemotes) and the Items / Equipment picker (kPickerRemotes) show every other player; the line below
    // stays as a guard should the party ever outgrow the picker.
    const std::size_t limit=mainPageRows?kRemotes:kPickerRemotes;
    static bool loggedLeftOut=false;
    if(!loggedLeftOut && !mainPageRows && players>kPickerRemotes+1){
        loggedLeftOut=true;
        LogLine("party menu: %u players, but the equipment picker shows %zu other players; the rest are left out of it",
            players,static_cast<std::size_t>(kPickerRemotes));
    }
    // Only the players in the party: without this a friend who left keeps a row with his last HP.
    const unsigned here=party_page::MemberMask(NetLinkPartyOnline(),NetLinkPartyMask(),NetLinkPlayerId(),NetLinkPeerAgeMs());
    for(unsigned id=0;id<players && id<kPartyPlayerCount && k<limit;++id){
        if(id==NetLinkPlayerId())continue;
        if(!((here>>id)&1u))continue;
        if(!PrepareRemote(remotes[k],static_cast<int>(id)))continue;
        {
            // his live HP / MP (avatar packets) for the main page's blocks (sheet +0 / +4 HP, +0x180 / +0x184 MP)
            PeerPose pose{};
            if(NetLinkPlayerNow(id,pose) && pose.maxHp>0){
                auto* sheet=reinterpret_cast<std::int32_t*>(remotes[k].sheet);
                sheet[0]=pose.hp;sheet[1]=pose.maxHp;
                if(pose.maxMp>0){sheet[0x60]=pose.mp;sheet[0x61]=pose.maxMp;}
            }
        }
        rows[n]=rows[0];
        rows[n].player=static_cast<std::uint8_t>(id+1);rows[n].remote=true;
        Write(rows[n].row,0,std::int16_t(4+k));
        Write(rows[n].row,2,std::int16_t{14});
        Write(rows[n].row,8,reinterpret_cast<std::uintptr_t>(remotes[k].name));
        Write(rows[n].row,0x10,std::uintptr_t{0});
        Write(rows[n].row,0x18,remotes[k].sheet);
        ++n;++k;
    }
    for(std::size_t j=k;j<kRemotes;++j)remotes[j].player=-1;
    if(!k)return 0;  // nobody else's equipment yet: the native picker as it is
    for(int i=1;i<count && n<rows.size();++i){
        std::memcpy(rows[n].row,static_cast<const std::uint8_t*>(nativeRoster)+8+i*0x20,0x20);
        rows[n].player=0;rows[n].remote=false;++n;
    }
    const auto copied=std::min(n,capacity);
    std::copy_n(rows.begin(),copied,out);
    return copied;
}
const Remote* RemoteOfPlayer(std::uint8_t player){
    for(const auto& r:remotes)if(r.player>=0 && r.player+1==player)return &r;
    return nullptr;
}

std::size_t PartyMenuMembers(const void* nativeRoster,PartyMenuMember* out,std::size_t capacity) {
    return OnlineMembers(nativeRoster,out,capacity);
}

namespace {
// This bounded experiment covers the native Items/Equipment character picker
// (UI states 1..9). The status/forms picker is a separate ten-bit list and must
// not see these virtual indices. Native menu construction and destruction
// always keep their original four physical rows and original stat sheets.
bool experimental=false;
bool buildingRows=false;
bool pickerSession=false;
unsigned pickerBuild=0;
std::array<PartyMenuMember,10> virtualRows{};
std::size_t virtualCount=0;
using Accessor=std::uintptr_t(__fastcall*)(void*,int);
Accessor orig660=nullptr,orig670=nullptr,orig680=nullptr,orig6c0=nullptr,
    orig6d0=nullptr,orig6f0=nullptr,orig700=nullptr,orig710=nullptr,orig720=nullptr;
Accessor orig960=nullptr;
using Picker=void(__fastcall*)(int);
Picker origPicker=nullptr;
using Equip=void(__fastcall*)(unsigned);
Equip origEquip=nullptr;
using GearSlot=int(__fastcall*)(int,unsigned);
GearSlot origArmor=nullptr,origAccessory=nullptr;
using WeaponSlot=int(__fastcall*)(unsigned);
WeaponSlot origWeapon=nullptr;
GearSlot origFormWeapon=nullptr;
using RemoveStock=std::uintptr_t(__fastcall*)(unsigned,int);
using Reload=void(__fastcall*)(int,int,std::int16_t,void*);
RemoveStock origRemoveStock=nullptr;
Reload origReload=nullptr;
// exe+0x3C4720(item): how many the party has (a key item: 1 / 0), not just whether (the lists' "x N" too).
using Stock=int(__fastcall*)(unsigned);
Stock origStock=nullptr;
using Record=std::uintptr_t(__fastcall*)(std::uintptr_t,int);
Record origRecord=nullptr;
using Refresh=void(__fastcall*)(void*,int);
Refresh origRefresh=nullptr;
using CommitState=void(__fastcall*)();
using SetState=void(__fastcall*)(int,int);
CommitState origCommitState=nullptr;
SetState origSetState=nullptr;
using BuildItems=void(__fastcall*)(void*,int,int);
BuildItems origBuildItems=nullptr;

bool EquipmentState(int state){return state>=1 && state<=9;}
// The main page: its card builder ran with virtual rows in this menu state; until the state changes or a picker opens.
bool mainOn=false, cardsBuild=false;
int mainState=-1;
std::size_t cardCount=0;
// The main page shows every player and the two companions: up to eight cards (six players and both companions). The
// game's card pane (Tz::MenuObj, 0x1900 bytes) holds four, so cards 5 to 8 are built in a second pane of ours
// (BuildCards); its HP / MP blocks need the bigger block array (BlockPatches). Without those, four.
constexpr std::size_t kMainCardsMax=8;
bool sevenCards=false;     // the second pane and the bigger block array are ready (up to kMainCardsMax cards)
std::size_t rowBase=0;     // the card build's second pass: the second pane's card i is row rowBase + i
// The menu model pool the game uses now (*(exe+0x9006D0)) is our big one (AdjustMenuPool): more than three card models
// need it (two of one skin do not fit in the game's own, which crashes). Without it, the game's three cards.
std::uintptr_t ourPoolBegin=0, ourPoolEnd=0;
bool OurMenuPool(){
    const auto heap=*reinterpret_cast<const std::uintptr_t*>(GameBase()+0x9006D0);
    return heap && heap>=ourPoolBegin && heap<ourPoolEnd;
}
std::size_t MainCardLimit(){return !OurMenuPool()?3:sevenCards?kMainCardsMax:4;}
bool MainActive(){
    return online && mainOn && !pickerSession && CoopOn() &&
           *reinterpret_cast<const std::uint8_t*>(GameBase()+0x7435D0)==10 &&
           *reinterpret_cast<const int*>(GameBase()+0xBEE64C)==mainState;
}
// The main page's card builder (exe+0x306400..) and its HP / MP blocks (build exe+0x367B50, refresh exe+0x368B10).
bool MainCaller(const void* p){
    const auto caller=reinterpret_cast<std::uintptr_t>(p)-GameBase();
    return ((caller>=0x306400 && caller<0x306790) || (caller>=0x367B50 && caller<0x368E00)) && (cardsBuild || MainActive());
}
bool EquipmentCaller(const void* p) {
    const auto caller=reinterpret_cast<std::uintptr_t>(p)-GameBase();
    return caller>=0x34B000 && caller<0x35A000;
}
// A roster accessor's caller that sees the virtual rows: the Items / Equipment picker, or the main page.
bool MenuCaller(const void* p){return EquipmentCaller(p) || MainCaller(p);}

bool PickerContext() {
    if(!experimental || !CoopOn() ||
       *reinterpret_cast<const std::uint8_t*>(GameBase()+0x7435D0)!=10)return false;
    const auto state=*reinterpret_cast<const int*>(GameBase()+0xBEE64C);
    return pickerBuild || (pickerSession && EquipmentState(state)) || cardsBuild || MainActive();
}
bool MakeRows(void* roster) {
    if(buildingRows || !PickerContext() || roster!=*reinterpret_cast<void**>(GameBase()+0xBEEC28))return false;
    const int nativeCount=Read<int>(roster,0);
    if(nativeCount<1 || nativeCount>4)return false;
    buildingRows=true;
    mainPageRows=online && !pickerSession && !pickerBuild;
    const auto nextCount=PartyMenuMembers(roster,virtualRows.data(),virtualRows.size());
    mainPageRows=false;
    buildingRows=false;
    // A disconnected peer cannot invalidate a row while native UI holds its
    // sheet pointer. Keep the last private preview until leaving the menu.
    if(!nextCount)return pickerSession && virtualCount!=0;
    virtualCount=nextCount;
    if(online && !pickerSession && !pickerBuild)virtualCount=std::min(virtualCount,MainCardLimit());  // the main page's cards
    return virtualCount!=0;
}
const PartyMenuMember* Row(void* roster,int index) {
    return MakeRows(roster) && index>=0 && rowBase+std::size_t(index)<virtualCount
        ? &virtualRows[rowBase+index] : nullptr;
}
bool RemoteSelected() {
    if(!PickerContext())return false;
    auto* roster=*reinterpret_cast<void**>(GameBase()+0xBEEC28);
    const int selected=*reinterpret_cast<const std::int16_t*>(GameBase()+0xBEEC32);
    const auto* row=Row(roster,selected);
    return row && row->remote;
}
// Online: the selected row's other player (his private record), else null.
const Remote* SelectedRemote(){
    if(!online || !PickerContext())return nullptr;
    auto* roster=*reinterpret_cast<void**>(GameBase()+0xBEEC28);
    const int selected=*reinterpret_cast<const std::int16_t*>(GameBase()+0xBEEC32);
    const auto* row=Row(roster,selected);
    return row && row->remote?RemoteOfPlayer(row->player):nullptr;
}
void ReadOnly(const char* what){
    static int logs=0;
    if(logs++<10)LogLine("party menu: %s refused: another player's equipment is read-only",what);
}
// A Drive Form's record id (exe+0x355200 / exe+0x2FC630 take one) -> its form index k (save+0x32F4 + 0x38 * k), -1: none.
int FormIndex(int id){
    const auto record=Fn<std::uintptr_t(__fastcall*)(std::uintptr_t,int)>(0x3A1410)(GameBase()+0x9ABDA0,id);
    const auto first=GameBase()+0x9A98B0+0x32F4;
    if(!record || record<first || (record-first)%0x38)return -1;
    const auto k=static_cast<int>((record-first)/0x38);
    return k<kGearForms?k:-1;
}
using FormWeapon=int(__fastcall*)(int);
FormWeapon origFormOf=nullptr;
// exe+0x2FC630(id): that form's Keyblade, from our save. For another player's row: his.
int __fastcall FormWeaponOf(int id){
    const auto caller=reinterpret_cast<std::uintptr_t>(_ReturnAddress())-GameBase();
    if(!((caller>=0x34B000 && caller<0x35A000) || (caller>=0x369000 && caller<0x36A000)))return origFormOf(id);
    const Remote* r=SelectedRemote();
    if(!r)return origFormOf(id);
    const int k=FormIndex(id);
    return k>=0?r->forms[k]:origFormOf(id);
}
// The host changes the selected other player's slot: sent to his game, shown at once on his private record.
// Anyone else: refused (only the host changes another player's equipment).
void HostEdit(PartyGearSlot kind,int slot,unsigned item,const char* what){
    const Remote* selected=SelectedRemote();
    if(!NetLinkIsHost() || !selected){ReadOnly(what);return;}
    Remote& r=remotes[selected-remotes];
    if(!r.record || !r.sheet || slot<0 || slot>7 || item>0xffff)return;
    auto* record=reinterpret_cast<std::uint8_t*>(r.record);
    std::size_t off=0;
    if(kind==PartyGearSlot::FormWeapon){
        if(slot>=kGearForms || !item || r.hisForms[slot]==item)return;
        const auto was=r.hisForms[slot];
        if(!PartyGearRequestEdit(static_cast<unsigned>(r.player),kind,slot,was,static_cast<std::uint16_t>(item)))return;
        r.forms[slot]=r.hisForms[slot]=static_cast<std::uint16_t>(item);
        LogLine("party menu: the host changes player %d's %s %d: %u -> %u",r.player+1,what,slot,was,item);
        return;
    }
    if(kind==PartyGearSlot::Weapon){if(slot!=0 || !item)return;}
    else if(kind==PartyGearSlot::Armor){if(slot>=record[0x10])return;off=0x14+2*std::size_t(slot);}
    else {if(slot>=record[0x11])return;off=0x24+2*std::size_t(slot);}
    const auto old=Read<std::uint16_t>(r.his,off);
    if(old==item)return;
    if(!PartyGearRequestEdit(static_cast<unsigned>(r.player),kind,slot,old,static_cast<std::uint16_t>(item)))return;
    Write(record,off,static_cast<std::uint16_t>(item));
    Write(r.his,off,static_cast<std::uint16_t>(item));
    Write(reinterpret_cast<void*>(r.sheet),0x260,std::int32_t{14});
    Fn<void(__fastcall*)(std::uintptr_t,std::uintptr_t)>(kSheetBuild)(r.sheet,r.record);
    Write(reinterpret_cast<void*>(r.sheet),0x260,std::int32_t{0x7fff});
    LogLine("party menu: the host changes player %d's %s: %u -> %u",r.player+1,what,old,item);
}
void __fastcall BuildItemList(void* list,int selection,int filter) {
    // Stock selections1..4 encode partyPlace+1, while5..8 encode equipped
    // records as partyPlace+5. A virtual place4 must not collide at selection5.
    // Alias only this read-only stock-build call; the first matching row is
    // the remote Sora, never the later native world ally at physical place3.
    // Online: another player's stock list (his place + 1, 5..7, would read a companion's list) is Sora's stock list
    // (selection 1: Sora's kinds of items), each item there only if HIS stock has it (GetStock): the host picks from
    // it; in other games GetStock answers no, so the list is empty.
    const Remote* remote=SelectedRemote();
    int place=-1;
    for(std::size_t i=0;i<kRemotes;++i)if(remote==&remotes[i])place=static_cast<int>(4+i);
    origBuildItems(list,remote && selection==place+1?1:selection,filter);
}
std::uintptr_t __fastcall Access660(void* p,int i) {auto* r=MenuCaller(_ReturnAddress())?Row(p,i):nullptr;return r?Read<std::int16_t>(r->row,4):orig660(p,i);}
std::uintptr_t __fastcall Access670(void* p,int i) {auto* r=MenuCaller(_ReturnAddress())?Row(p,i):nullptr;return r?Read<std::uintptr_t>(r->row,8):orig670(p,i);}
std::uintptr_t __fastcall Access680(void* p,int i) {
    auto* r=MenuCaller(_ReturnAddress())?Row(p,i):nullptr;
    if(!r)return orig680(p,i);
    return Fn<std::uintptr_t(__fastcall*)(int)>(0x3E60B0)(r->remote?1:Read<std::int16_t>(r->row,2));
}
std::uintptr_t __fastcall Access6c0(void* p,int i) {
    auto* r=MenuCaller(_ReturnAddress())?Row(p,i):nullptr;
    // The second card pane's pass (rows 4..): a card past the last row has none (0: the builder skips it), not the game's
    // own row of that number (which would show Donald and Goofy a second time).
    if(!r && rowBase && cardsBuild && MainCaller(_ReturnAddress()))return 0;
    if(!r)return orig6c0(p,i);
    // The main page skips a card whose row has no object (exe+0x306570): a remote player's card takes row 0's. Its model
    // is the one of the card's face id (exe+0x2FC5B0: our Sora's slot), so it shows our look, not his. Only there: in the
    // Items / Equipment picker native helpers could reach Player 1 through it (rows stay 0).
    if(r->remote && MainCaller(_ReturnAddress()))return Read<std::uintptr_t>(virtualRows[0].row,0x10);
    return Read<std::uintptr_t>(r->row,0x10);
}
std::uintptr_t __fastcall Access6d0(void* p,int i) {auto* r=MenuCaller(_ReturnAddress())?Row(p,i):nullptr;return r?Read<std::int16_t>(r->row,2):orig6d0(p,i);}
std::uintptr_t __fastcall Access6f0(void* p,int i) {auto* r=MenuCaller(_ReturnAddress())?Row(p,i):nullptr;return r?Read<std::int16_t>(r->row,0):orig6f0(p,i);}
std::uintptr_t __fastcall Access700(void* p,int i) {return MenuCaller(_ReturnAddress()) && MakeRows(p)?virtualCount:orig700(p,i);}
std::uintptr_t __fastcall Access710(void* p,int i) {auto* r=MenuCaller(_ReturnAddress())?Row(p,i):nullptr;return r?Read<std::uintptr_t>(r->row,0x18):orig710(p,i);}
std::uintptr_t __fastcall Access720(void* p,int place) {
    if(!MenuCaller(_ReturnAddress()) || !MakeRows(p))return orig720(p,place);
    for(std::size_t i=0;i<virtualCount;++i)
        if(Read<std::int16_t>(virtualRows[i].row,0)==place)return i;
    return std::uintptr_t(-1);
}
std::uintptr_t __fastcall Access960(void* p,int i) {
    auto* r=MenuCaller(_ReturnAddress())?Row(p,i):nullptr;
    if(!r)return orig960(p,i);
    if(r->remote)return online?1:0; // online: his Drive Forms' Keyblades (FormWeaponOf); the old two-player view: none
    const int nativeIndex=static_cast<int>(orig720(p,Read<std::int16_t>(r->row,0)));
    return nativeIndex>=0?orig960(p,nativeIndex):0;
}
// The main page's face card of a row: exe+0x2FC5B0(roster, i) looks the row up among the party's places and gives its
// card's object (0x236, the player's placeholder, which becomes OUR body and look; 0x319 / 0x31A for the members). A
// remote player has no place: his card gets the object of the look he wears (Sora's 0x54 through his skin, or a body
// character's own), so it shows him, not us. exe+0x2FC920(roster, i) asks whether the row has a card (his: yes).
using RowFn=std::uint32_t(__fastcall*)(void*,int);
RowFn origFace=nullptr, origHasCard=nullptr;
int NativeIndex(void* roster,const PartyMenuMember& r){
    const int i=static_cast<int>(orig720(roster,Read<std::int16_t>(r.row,0)));
    return i>=0?i:0;
}
std::uint32_t __fastcall FaceOf(void* p,int i){
    auto* r=MainCaller(_ReturnAddress())?Row(p,i):nullptr;
    if(!r)return origFace(p,i);
    if(r->remote){
        const std::uint32_t look=CharacterSkinObjectForPlayer(0x54,static_cast<unsigned>(r->player-1));
        return look?look:origFace(p,0);
    }
    return origFace(p,NativeIndex(p,*r));
}
std::uint32_t __fastcall HasCard(void* p,int i){
    auto* r=MainCaller(_ReturnAddress())?Row(p,i):nullptr;
    if(!r)return origHasCard(p,i);
    return r->remote?1u:origHasCard(p,NativeIndex(p,*r));
}
// The card builder: virtual rows while it runs; four rows open its two three-card limits for this call.
using CardsFn=void(__fastcall*)();
CardsFn origCards=nullptr;
void PatchByte(std::uintptr_t rva,std::uint8_t from,std::uint8_t to){
    auto* b=reinterpret_cast<std::uint8_t*>(GameBase()+rva);
    DWORD old=0;
    if(*b!=from || !VirtualProtect(b,1,PAGE_EXECUTE_READWRITE,&old))return;
    *b=to;FlushInstructionCache(GetCurrentProcess(),b,1);
    DWORD ignored=0;VirtualProtect(b,1,old,&ignored);
}
// The second card pane: a Tz::MenuObj of ours (the game's constructor exe+0x2FE790, four cards), for cards 5 to 7. The
// game's card builder takes its pane once (exe+0x2F5F00 at exe+0x3064D3), lists it in the 2D objects when it isn't
// (exe+0x2FFBA0), and from then the game updates and draws it like its own. It is cleared with the game's pane
// (ClearPane) and kept for the next menu: it is never freed.
constexpr std::uintptr_t kPaneSlot=0xBEE660;   // Tz::MenuObj*: the menu's card pane (exe+0x2F5F00 returns it)
constexpr std::uintptr_t kBlockArray=0xBF0D70;  // the HP / MP blocks (SevenBlocks)
constexpr std::uintptr_t kCardsLoading=0xBEED64;  // u8: the builder found a card still loading (it runs again)
alignas(16) std::uint8_t pane2Memory[0x1900];
void* pane2=nullptr;
bool paneHooked=false;
using PaneFn=void*(__fastcall*)(void*,int);
using ClearFn=void(__fastcall*)(void*);
ClearFn origClear=nullptr;
// exe+0x2FEF00 (pane): frees its cards' models and takes it out of the 2D objects (every page change, and the pane's
// destructor when the menu closes). The second pane goes with the game's.
void __fastcall ClearPane(void* p){
    origClear(p);
    if(pane2 && p!=pane2 && p==*reinterpret_cast<void**>(GameBase()+kPaneSlot))origClear(pane2);
}
// exe+0x36B810 / exe+0x36B820: the menu's model files were asked for (their group 5100 dropped first) / are all back. The
// game's main page clears its cards in between (exe+0x303B55: asked for and not back).
using ModelStateFn=bool(__fastcall*)();
// The main page's rows for a card build (cardsBuild stays on for it). False: the game's own roster.
bool MainRows(){
    auto* roster=*reinterpret_cast<void**>(GameBase()+0xBEEC28);
    mainOn=true;mainState=*reinterpret_cast<const int*>(GameBase()+0xBEE64C);
    cardsBuild=true;
    rowBase=0;
    const bool rows=roster && MakeRows(roster);
    cardCount=rows?virtualCount:0;
    if(!rows)mainOn=false;
    return rows;
}
void __fastcall BuildCards(){
    if(!online){origCards();return;}
    // The page's ready step drops group 5100 (exe+0x36B6C0) and builds its cards right away, from the files the drop only
    // marked; the next update clears them (exe+0x303B6A) and the cards are built again once the files are back. When the
    // game also lays its files out between the two (a room change waiting behind the menu: the pause menu opened after a
    // skipped cutscene), the marked files are moved or freed under the card built from them: its model is gone when the
    // pane updates it (exe+0x300340, the card's object read through a stale pointer) or releases it (exe+0x1A50DD). No
    // card is built while the files are out: the build is asked for again.
    if(Fn<ModelStateFn>(0x36B810)() && !Fn<ModelStateFn>(0x36B820)()){
        *reinterpret_cast<std::uint8_t*>(GameBase()+kCardsLoading)=1;
        static int skipped=0;
        if(skipped++<12)LogLine("party menu: the menu's model files are out: no card is built until they are back");
        // The page makes its HP / MP blocks right after this call, once: they need our rows now (the friend had no block).
        MainRows();
        cardsBuild=false;
        return;
    }
    if(!MainRows()){cardsBuild=false;origCards();return;}
    const bool four=cardCount>=4;
    if(four){PatchByte(0x30650B,3,4);PatchByte(0x306532,3,4);}
    origCards();
    if(four){PatchByte(0x30650B,4,3);PatchByte(0x306532,4,3);}
    void** slot=reinterpret_cast<void**>(GameBase()+kPaneSlot);
    // fewer cards now (a player left while the menu is open): the second pane's old cards go (it is built again below for
    // cards 5 on; otherwise a card would stay drawn)
    const int secondWants=cardCount>4?static_cast<int>(cardCount-4):0;
    if(pane2 && *reinterpret_cast<const int*>(static_cast<std::uint8_t*>(pane2)+0xF48)>secondWants)origClear(pane2);
    if(cardCount>4 && sevenCards && *slot){
        if(!pane2)pane2=Fn<PaneFn>(0x2FE790)(pane2Memory,4);
        // the second pass: the same builder on our pane, its cards 0.. are rows 4.. (three by its own limit, four with the
        // same limit patch as the first pass: eight cards)
        auto* loading=reinterpret_cast<std::uint8_t*>(GameBase()+kCardsLoading);
        const std::uint8_t firstLoading=*loading;
        void* const main=*slot;
        const bool fourMore=cardCount>=8;
        *slot=pane2;rowBase=4;
        if(fourMore){PatchByte(0x30650B,3,4);PatchByte(0x306532,3,4);}
        origCards();
        if(fourMore){PatchByte(0x30650B,4,3);PatchByte(0x306532,4,3);}
        rowBase=0;*slot=main;
        *loading=static_cast<std::uint8_t>(*loading|firstLoading);
    }
    cardsBuild=false;
    static int logs=0;
    if(logs++<5)LogLine("party menu: the main page's cards: %zu rows (you, the other players, then the companions)%s",cardCount,
        cardCount>4?", cards 5 on in our second pane":"");
}
// Where the cards go: each model over its HP / MP block. The game lines the blocks up leftwards from the right, 96
// units apart (block i of n at x = -96 * (n - i), its root's +0x1C8, 80 px a block); seven would leave the screen, so
// seven are moved right by 100 (BuildBlocks); seven fill the width, so eight are drawn at 88% (the root's +0x1D0 scale)
// and 80 apart (at full size each block would cover its left neighbour's HP / MP numbers). The models stand in the
// space right of the command list (the setter's sixth argument, the card camera's horizontal offset: about 0.84 px a
// unit, 0 = the screen's middle less 20 px; the game's three cards are at -18 / 80 / 178); further left the list
// covers them, so with four or more cards they are spread evenly from -85 to 225, in the blocks' order, and smaller
// the more there are (the scale vector at model slot +0x20, applied by the pane's update every frame); h is the
// camera's vertical offset (the game's 0x60).
constexpr int kBlockStep=96, kSevenBlockShift=100, kEightBlockStep=80, kEightBlockShift=74;
constexpr float kEightBlockScale=0.88f;
int BlockX(std::size_t n,std::size_t i){
    if(n>=8)return -kEightBlockStep*static_cast<int>(n-i)+kEightBlockShift;
    return -kBlockStep*static_cast<int>(n-i)+(n>=7?kSevenBlockShift:0);
}
struct CardLayout{int h;float scale;};
CardLayout LayoutFor(std::size_t n){
    if(n<=4)return {72,1.0f};
    if(n==5)return {74,0.9f};
    if(n==6)return {76,0.8f};
    if(n==7)return {78,0.7f};
    return {80,0.62f};
}
constexpr int kCardLeft=-85, kCardRight=212;
int CardX(std::size_t n,std::size_t i){
    return n<2?kCardLeft:kCardLeft+static_cast<int>(i)*(kCardRight-kCardLeft)/static_cast<int>(n-1);
}
// With one row more in the list (PartyMenuBesideList) nothing may lie under it: the blocks share the space from the
// list to the right edge (six or more go past the page's frame), each drawn smaller around its bottom, and every model
// stands over its own block with room for a line of text (the ready tags) between.
bool besideList=false;
constexpr float kBesideLeft=160.0f, kBesideScaleMax=0.8f;
constexpr int kNameX=547, kNameY=265;  // a block's name at BlockX 0 (measured)
constexpr int kBlockBottom=322, kBesideBottom=317, kBarHang=14, kModelToName=234, kModelMiddle=253;
struct Beside{
    float step,scale;
    explicit Beside(std::size_t n):step(((n<=5?500.0f:n==6?574.0f:582.0f)-kBesideLeft)/static_cast<float>(n)),
        scale(step/kBlockStep<kBesideScaleMax?step/kBlockStep:kBesideScaleMax){}
    float Middle(std::size_t i)const{return kBesideLeft+step*(static_cast<float>(i)+0.5f);}
    // a place in block i: x from its name's middle, y as in the full-size block
    int X(std::size_t i,int x)const{return static_cast<int>(std::lround(Middle(i)+scale*static_cast<float>(x)));}
    int Y(int y)const{return static_cast<int>(std::lround(kBesideBottom+scale*static_cast<float>(y-kBlockBottom)));}
    float ModelScale(std::size_t n)const{return n<=6?0.68f:n==7?0.62f:0.55f;}
};
bool IsBeside(std::size_t n){return besideList && n>=4;}
// One part of a block (0x1F8 bytes and up): its place is its parent's plus an offset; its picture has a scale, its text a
// height. The game sets all four again on every build.
constexpr std::size_t kBlockBytes=0x18D0, kPartOffset=0x1C8, kPartScale=0x1D0, kPartTextOffset=0x200, kPartTextHeight=0x20C;
constexpr std::size_t kNamePanel=0x220;
constexpr int kNameUp=-33, kRowsX=-43, kRowsY=22;  // the name over the block's root; the LV / HP / MP rows from the name
struct BlockPart{std::size_t at;int x,y;bool text;};
constexpr BlockPart kBlockParts[]={
    {0x418,0,15,false},{0x610,0,30,false},{0x808,0,15,false},{0xA00,0,30,false},      // the HP and MP bars
    {0xBF8,0,0,true},{0xE18,0,15,true},{0x1038,0,30,true},                            // "LV", "HP", "MP"
    {0x1258,86,0,true},{0x1478,86,15,true},{0x1698,86,30,true}};                      // their numbers
void PlaceBlockBeside(std::uint8_t* block,const Beside& at,std::size_t i){
    const auto offset=[&](std::size_t part,int x,int y){
        *reinterpret_cast<int*>(block+part+kPartOffset)=x;*reinterpret_cast<int*>(block+part+kPartOffset+4)=y;
    };
    const auto text=[&](std::size_t part,float x,float y){
        auto* o=reinterpret_cast<float*>(block+part+kPartTextOffset);o[0]=x;o[1]=y;
        auto* h=reinterpret_cast<int*>(block+part+kPartTextHeight);*h=static_cast<int>(static_cast<float>(*h)*at.scale);
    };
    const auto scale=[&](std::size_t part){*reinterpret_cast<float*>(block+part+kPartScale)=at.scale;};
    const int x=at.X(i,0),rootY=at.Y(kNameY-kNameUp),nameY=at.Y(kNameY);
    const int nameUp=nameY-(rootY+kNameUp);  // the game adds the full-size distance
    offset(0,x-kNameX,rootY-(kNameY-kNameUp));scale(0);text(0,0.0f,static_cast<float>(nameUp));
    offset(kNamePanel,0,nameUp);scale(kNamePanel);
    for(const BlockPart& p:kBlockParts){
        const int bar=p.text?0:static_cast<int>(std::lround(kBarHang*(1.0f-at.scale)));  // a bar hangs that far below its place
        offset(p.at,at.X(i,kRowsX+p.x)-(x+kRowsX),at.Y(kNameY+kRowsY+p.y)-(nameY+kRowsY)-bar);scale(p.at);
        if(p.text)text(p.at,0.0f,0.0f);
    }
}
// exe+0x367B50(a, b, mode): makes the HP / MP blocks (mode 4: one for each roster row, exe+0x2FC700 = our rows).
using BlocksFn=void(__fastcall*)(void*,void*,int);
BlocksFn origBlocks=nullptr;
void __fastcall BuildBlocks(void* a,void* b,int mode){
    origBlocks(a,b,mode);
    const bool beside=IsBeside(virtualCount);
    if(!online || mode!=4 || (virtualCount<7 && !beside) || !MainActive())return;
    auto* array=*reinterpret_cast<std::uint8_t* const*>(GameBase()+kBlockArray);
    if(!array || *reinterpret_cast<const std::uint64_t*>(array-8)<virtualCount)return;  // its count, before it
    if(beside){
        const Beside at(virtualCount);
        for(std::size_t i=0;i<virtualCount;++i)PlaceBlockBeside(array+i*kBlockBytes,at,i);
        return;
    }
    for(std::size_t i=0;i<virtualCount;++i){
        *reinterpret_cast<int*>(array+i*kBlockBytes+kPartOffset)=BlockX(virtualCount,i);
        if(virtualCount>=8)*reinterpret_cast<float*>(array+i*kBlockBytes+kPartScale)=kEightBlockScale;
    }
}
// The HP / MP blocks under the cards: an array the pause menu makes when it opens (exe+0x368670 from exe+0x304EA0;
// exe+0xBF0D70 holds it, 0 while no menu is open) of four 0x18D0-byte blocks, and three loops over all four. Eight
// cards need eight: the array's size and count and the loops' four, patched together while no array exists (the game's
// own frees it with the count it was made with, exe+0x368470). Single player keeps three cards; the extra blocks stay
// unused.
struct CodePatch{std::uintptr_t rva;std::uint8_t from[6];std::uint8_t to[6];std::size_t n;};
const CodePatch kBlockPatches[]={
    {0x3686CD,{0xB9,0x48,0x63,0x00,0x00},{0xB9,0x88,0xC6,0x00,0x00},5},  // new[] size: 8 + 4 * 0x18D0 -> 8 + 8 * 0x18D0
    {0x368701,{0x41,0xBE,0x04,0x00,0x00,0x00},{0x41,0xBE,0x08,0x00,0x00,0x00},6},  // the count it stores and builds
    {0x367C5B,{0x83,0xFD,0x04},{0x83,0xFD,0x08},3},  // exe+0x367B50 (build): every block
    {0x36890A,{0x44,0x8D,0x7E,0x04},{0x44,0x8D,0x7E,0x08},4},  // exe+0x3688D0
    {0x368E5F,{0x83,0xFD,0x04},{0x83,0xFD,0x08},3},  // exe+0x368D60
};
enum class Blocks{kNotYet,kDone,kFailed};
Blocks blocks=Blocks::kNotYet;
void WriteCode(std::uintptr_t rva,const std::uint8_t* bytes,std::size_t n){
    auto* at=reinterpret_cast<std::uint8_t*>(GameBase()+rva);
    DWORD old=0;
    if(!VirtualProtect(at,n,PAGE_EXECUTE_READWRITE,&old))return;
    std::memcpy(at,bytes,n);
    FlushInstructionCache(GetCurrentProcess(),at,n);
    DWORD ignored=0;VirtualProtect(at,n,old,&ignored);
}
// True once the eight blocks are in; false while a menu holds the four-block array (try again later) or for good.
bool SevenBlocks(){
    if(blocks!=Blocks::kNotYet)return blocks==Blocks::kDone;
    if(*reinterpret_cast<void* const*>(GameBase()+kBlockArray))return false;  // a menu is open: its array has four
    for(const auto& p:kBlockPatches)
        if(!kh2coop::ExeCodeIs(p.rva, p.from, p.n)){
            blocks=Blocks::kFailed;
            LogLine("party menu: the HP / MP block code at exe+0x%llX is not as expected: four cards at most",
                static_cast<unsigned long long>(p.rva));
            return false;
        }
    for(const auto& p:kBlockPatches)WriteCode(p.rva,p.to,p.n);
    blocks=Blocks::kDone;
    LogLine("party menu: the pause menu makes eight HP / MP blocks (up to eight cards: every player and both companions)");
    return true;
}
void ScaleCardModel(void* pane,int card,float scale){
    auto* base=static_cast<std::uint8_t*>(pane);
    const std::uint8_t model=base[0xF44+card];
    if(model>=4)return;
    auto* s=reinterpret_cast<float*>(base+0x840+model*0x1C0+0x20);
    s[0]=s[1]=s[2]=scale;s[3]=1.0f;
}
// The card setter (pane, card, face, x, ?, y, height): four cards in the three cards' space. A remote player's card
// (face = his look's object, FaceOf) builds his model as it is, when it's loaded (character_skin.cpp MenuModel).
using CardFn=void(__fastcall*)(void*,int,std::uint32_t,int,int,int,int);
CardFn origCard=nullptr;
void __fastcall SetCard(void* pane,int card,std::uint32_t face,int x,int a5,int y,int h){
    const bool placed=cardsBuild && cardCount>=4 && card>=0 && card<4;
    const std::size_t row=rowBase+static_cast<std::size_t>(card);
    CardLayout layout=LayoutFor(cardCount);
    if(placed && IsBeside(cardCount)){
        const Beside at(cardCount);
        layout={at.Y(kNameY)-kModelToName,at.ModelScale(cardCount)};
        y=at.X(row,0)-kModelMiddle;h=layout.h;
    }else if(placed){
        // over its block (CardX); the game's three cards: -18, 80, 178 at 0x60
        y=CardX(cardCount,row);h=layout.h;
    }
    const bool remote=cardsBuild && card>=0 && row<virtualCount && virtualRows[row].remote;
    if(remote)CharacterSkinRemoteCard(true);
    origCard(pane,card,face,x,a5,y,h);
    if(remote)CharacterSkinRemoteCard(false);
    if(placed && layout.scale!=1.0f)ScaleCardModel(pane,card,layout.scale);
}
void LeavePicker(int nextState);
void __fastcall BuildPicker(int selected) {
    ++pickerBuild;
    auto* roster=*reinterpret_cast<void**>(GameBase()+0xBEEC28);
    if(!pickerSession && MakeRows(roster)) {
        auto* stored=reinterpret_cast<std::int16_t*>(GameBase()+0xBEEC32);
        const int nativeIndex=*stored;
        const int place=static_cast<int>(orig6f0(roster,nativeIndex>=0 && nativeIndex<Read<int>(roster,0)?nativeIndex:0));
        for(std::size_t i=0;i<virtualCount;++i)
            if(!virtualRows[i].remote && Read<std::int16_t>(virtualRows[i].row,0)==place)
                {*stored=static_cast<std::int16_t>(i);break;}
        selected=*stored; // The native builder also takes its highlight as an argument.
        pickerSession=true;
    }
    // Only this native builder has a fixed four-row loop. Its list and text
    // objects are dynamically allocated; the character getter rows are ours.
    // Extend its verified immediate only during this game-thread invocation,
    // restoring it before return (including normal single-player operation).
    const auto loop=reinterpret_cast<std::uint8_t*>(GameBase()+0x350056);
    DWORD protect=0;
    const bool fifth=MakeRows(roster) && virtualCount>4;
    bool patched=false;
    if(fifth && loop[0]==0x83 && loop[1]==0xfb && loop[2]==4 &&
       VirtualProtect(loop,3,PAGE_EXECUTE_READWRITE,&protect)) {
        loop[2]=static_cast<std::uint8_t>(virtualCount);FlushInstructionCache(GetCurrentProcess(),loop,3);patched=true;
    }
    if(fifth && !patched) {
        // Never expose five indices to a four-row native list on failure.
        LeavePicker(0);--pickerBuild;origPicker(selected);return;
    }
    origPicker(selected);
    if(patched) {
        loop[2]=4;FlushInstructionCache(GetCurrentProcess(),loop,3);
        DWORD ignored=0;VirtualProtect(loop,3,protect,&ignored);
    }
    --pickerBuild;
}
void LeavePicker(int nextState) {
    if(!pickerSession || EquipmentState(nextState))return;
    auto* stored=reinterpret_cast<std::int16_t*>(GameBase()+0xBEEC32);
    int nativeIndex=0;
    auto* roster=*reinterpret_cast<void**>(GameBase()+0xBEEC28);
    // no roster: the menu closed from the page itself (Start), and this is the next menu
    if(roster && *stored>=0 && std::size_t(*stored)<virtualCount && !virtualRows[*stored].remote)
        nativeIndex=static_cast<int>(orig720(roster,Read<std::int16_t>(virtualRows[*stored].row,0)));
    *stored=static_cast<std::int16_t>(std::max(0,nativeIndex));
    pickerSession=false;
}
void __fastcall CommitMenuState() {
    LeavePicker(*reinterpret_cast<const int*>(GameBase()+0x7435D8));
    origCommitState();
}
void __fastcall SetMenuState(int state,int substate) {
    LeavePicker(state);origSetState(state,substate);
}
std::uintptr_t __fastcall GetRecord(std::uintptr_t base,int id) {
    // ID 14 normally aliases Sora. Redirect only the selected virtual member,
    // only this UI, and only the real character-record base.
    const auto caller=reinterpret_cast<std::uintptr_t>(_ReturnAddress())-GameBase();
    if(caller>=0x34B000 && caller<0x36C000 && id==14 && base==GameBase()+0x9ABDA0 && RemoteSelected()){
        const Remote* r=SelectedRemote();return r?r->record:origRecord(base,id);
    }
    return origRecord(base,id);
}
int __fastcall GetStock(unsigned item) {
    const auto caller=reinterpret_cast<std::uintptr_t>(_ReturnAddress())-GameBase();
    // Online: the equipment lists (0x34B000..) and the code that draws their "x N" counts (0x369000..).
    const bool menu=(caller>=0x34B000 && caller<0x35A000) || (online && caller>=0x369000 && caller<0x36A000);
    if(!menu || !RemoteSelected())return origStock(item);
    // The host picks from his stock (as he last sent it), with his counts; anyone else may not pick for him.
    const Remote* remote=SelectedRemote();
    PartyGearView view{};
    if(!NetLinkIsHost() || !remote || !PartyGearOf(static_cast<unsigned>(remote->player),view))return 0;
    auto metadata=Fn<std::uintptr_t(__fastcall*)(unsigned)>(0x3E39A0)(item);
    if(!metadata)return 0;
    const auto index=Read<std::uint16_t>(reinterpret_cast<void*>(metadata),0x12);
    if(Read<std::uint8_t>(reinterpret_cast<void*>(metadata),3)&1)
        return index<sizeof(view.stockFlags)*8 && (view.stockFlags[index/8]&(1u<<(index%8)))?1:0;
    if(Read<std::uint8_t>(reinterpret_cast<void*>(metadata),2)==0x13)return 0;  // as the game's own: never counted
    return index<sizeof(view.stockCounts)?view.stockCounts[index]:0;
}
// True: the selected row is a companion this game may not dress (own_rules::MayEquip).
bool HostsCompanion(){
    if(*reinterpret_cast<const std::uint8_t*>(GameBase()+0x7435D0)!=10)return false;
    const int selected=*reinterpret_cast<const std::int16_t*>(GameBase()+0xBEEC32);
    if(own_rules::MayEquip(OwnCharacterGearKey()!=0,selected))return false;
    static int logs=0;
    if(logs++<10)LogLine("party menu: change refused: on the host's save we change only our own Sora's gear");
    InfoPanelNotice(L"Only the Host changes the gear of Donald, Goofy and guests. You dress your own Sora.",5000);
    return true;
}
// The Items page's "can be used on" test. The game asks once per press on a target (exe+0x34D8A8; its other caller never
// runs), not while the cursor rests there. A no makes it keep the item and say that it can't be used, but not why.
using CanUse=bool(__fastcall*)(int,int);
CanUse origCanUse=nullptr;
bool __fastcall CanUseItem(int item,int character) {
    if(!origCanUse(item,character))return false;
    void* roster=*reinterpret_cast<void**>(GameBase()+0xBEEC28);
    if(!OwnCharacterGearKey() || !roster)return true;
    const int own=static_cast<int>(orig6d0(roster,0));
    const bool wholeParty=(item>=5 && item<=7) || item==0x83;  // as exe+0x3C3D21: tried on every member
    const bool helpsOwn=wholeParty && Fn<bool(__fastcall*)(std::uintptr_t,int)>(0x3C3DA0)(Fn<std::uintptr_t(__fastcall*)(int)>(0x3E39A0)(item),own);
    if(own_rules::MayUseItem(true,wholeParty,character==own,helpsOwn))return true;
    static int logs=0;
    if(logs++<10)LogLine("party menu: item %d refused: on the host's save we use items only for our own Sora",item);
    InfoPanelNotice(L"Only the Host uses items on Donald, Goofy and guests. Use yours on your own Sora.",5000);
    return false;
}
void __fastcall ChangeGear(unsigned item) {
    if(HostsCompanion())return;
    if(!RemoteSelected()){origEquip(item);return;}
    const int selected=Fn<int(__fastcall*)(int)>(0x304E30)(2);
    const int kind=Fn<int(__fastcall*)(int)>(0x356110)(selected);
    auto list=Fn<std::uintptr_t(__fastcall*)()>(0x304DF0)();
    int slot=selected;
    for(int i=0;i<kind && i<5;++i)slot-=Fn<int(__fastcall*)(std::uintptr_t,int)>(0x34BC30)(list,i);
    if(kind==0)HostEdit(PartyGearSlot::Weapon,slot,item,"Keyblade");
    else if(kind==2)HostEdit(PartyGearSlot::Armor,slot,item,"armor");
    else if(kind==3)HostEdit(PartyGearSlot::Accessory,slot,item,"accessory");
    else if(kind==1){
        // A Drive Form's row: exe+0x3561A0(row) is its form's record id (as the game's own equip, exe+0x3550E7).
        const int k=FormIndex(Fn<int(__fastcall*)(int)>(0x3561A0)(selected));
        if(k>=0)HostEdit(PartyGearSlot::FormWeapon,k,item,"Drive Form Keyblade");
        else ReadOnly("a form Keyblade change");
    }
    else ReadOnly("another kind of change");
    // No optimistic local save/stock write: the owner ACK/snapshot is the truth.
}
int __fastcall ChangeArmor(int slot,unsigned item) {
    if(HostsCompanion())return 0;
    if(!RemoteSelected())return origArmor(slot,item);
    HostEdit(PartyGearSlot::Armor,slot,item,"armor");return 0;
}
int __fastcall ChangeAccessory(int slot,unsigned item) {
    if(HostsCompanion())return 0;
    if(!RemoteSelected())return origAccessory(slot,item);
    HostEdit(PartyGearSlot::Accessory,slot,item,"accessory");return 0;
}
int __fastcall ChangeWeapon(unsigned item) {
    if(HostsCompanion())return 0;
    if(!RemoteSelected())return origWeapon(item);
    HostEdit(PartyGearSlot::Weapon,0,item,"Keyblade");return 0;
}
int __fastcall ChangeFormWeapon(int form,unsigned item) {
    if(HostsCompanion())return 0;
    if(!RemoteSelected())return origFormWeapon(form,item);
    const int k=FormIndex(form);if(k>=0)HostEdit(PartyGearSlot::FormWeapon,k,item,"Drive Form Keyblade");else ReadOnly("a form Keyblade change");return 0;
}
std::uintptr_t __fastcall RemoveInventory(unsigned item,int owner) {
    if(EquipmentCaller(_ReturnAddress()) && RemoteSelected()) {
        LogLine("party menu: blocked unexpected local stock consumption during remote edit item=%u",item);return 0;
    }
    return StockSyncItemTake(origRemoveStock,item,owner,reinterpret_cast<std::uintptr_t>(_ReturnAddress())-GameBase());
}
void __fastcall QueueReload(int character,int kind,std::int16_t item,void* queue) {
    if(EquipmentCaller(_ReturnAddress()) && character==14 && RemoteSelected()) {
        LogLine("party menu: blocked remote proxy entering local actor reload queue");return;
    }
    origReload(character,kind,item,queue);
}
void __fastcall RefreshRows(void* p,int index) {
    if(!EquipmentCaller(_ReturnAddress()) || !MakeRows(p)){origRefresh(p,index);return;}
    for(std::size_t i=0;i<virtualCount;++i) {
        if(index>=0 && std::size_t(index)!=i)continue;
        const auto& row=virtualRows[i];
        if(!row.remote) {
            // Map local virtual rows back to their original physical index.
            const int place=Read<std::int16_t>(row.row,0);
            const int nativeIndex=static_cast<int>(orig720(p,place));
            if(nativeIndex>=0)origRefresh(p,nativeIndex);
        }
    }
}
template<class T,std::size_t N> bool Install(std::uintptr_t rva,const std::uint8_t(&bytes)[N],T detour,T& original,const char* name) {
    return InstallHook(rva,bytes,N,reinterpret_cast<void*>(detour),reinterpret_cast<void**>(&original),name);
}
// The menu's model pool. The game builds the main page's card models (and the other menus' 3D models) out of one
// allocator, kn::MemoryAllocator, that exe+0x19C3A0 makes inside a fixed 0x68000-byte buffer in its own data
// (exe+0x938730; exe+0x1512B0 and exe+0x150AF0 make it there, DAT exe+0x9006D0 holds it). That is room for the game's
// three cards. Four do not fit when two remote players wear the same skin: the second model's allocation comes back
// empty and the game writes through it (exe+0x14228E, writing address 0x70, from exe+0x1C224F).
// While co-op is on, that one pool is made in a bigger buffer of ours instead: the same allocator, the same code, only
// more room. The game makes it again at every load, over the same buffer, as it does with its own.
// The one hook on exe+0x19C3A0 is model_heap_grow.cpp's (which also makes the model heap bigger): this is the menu
// pool's adjuster, run for every make while co-op is on.
constexpr std::uintptr_t kMenuPoolRva=0x938730, kMenuPoolSize=0x68000, kOurMenuPoolSize=0x400000;
void AdjustMenuPool(void*& buffer,std::uintptr_t& size,std::uintptr_t /*callerRva*/){
    if(!CoopOn())return;
    if(reinterpret_cast<std::uintptr_t>(buffer)==GameBase()+kMenuPoolRva && size==kMenuPoolSize){
        static void* ours=VirtualAlloc(nullptr,kOurMenuPoolSize,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE);
        static int logs=0;
        if(ours){
            ourPoolBegin=reinterpret_cast<std::uintptr_t>(ours);ourPoolEnd=ourPoolBegin+kOurMenuPoolSize;
            if(logs++<3)LogLine("party menu: the menu's model pool is made in our %u KB buffer instead of the game's %u KB",
                unsigned(kOurMenuPoolSize/1024),unsigned(kMenuPoolSize/1024));
            buffer=ours;size=kOurMenuPoolSize;
            return;
        }
        if(logs++<3)LogLine("party menu: no memory for a bigger menu model pool (error %lu); the game's own is used",GetLastError());
    }
}
}
void PartyMenuInstallOnline(){
    if(experimental || SettingInt("KH2COOP_PARTY_VIEW",1)!=1){
        if(!experimental)LogLine("party menu: the other players' equipment view is off (PARTY_VIEW=0)");
        return;
    }
    bool ok=true;
#define PARTY_HOOK(rva,fn,orig,...) {constexpr std::uint8_t expected[]{__VA_ARGS__};ok=Install(rva,expected,fn,orig,"party view " #fn)&&ok;}
    PARTY_HOOK(0x2FC660,Access660,orig660,0x48,0x63,0xc2,0x48,0xc1,0xe0,0x05,0x0f)
    PARTY_HOOK(0x2FC670,Access670,orig670,0x48,0x63,0xc2,0x48,0xc1,0xe0,0x05,0x48)
    PARTY_HOOK(0x2FC680,Access680,orig680,0x48,0x63,0xc2,0x48,0xc1,0xe0,0x05,0x0f)
    PARTY_HOOK(0x2FC6C0,Access6c0,orig6c0,0x48,0x63,0xc2,0x48,0xc1,0xe0,0x05,0x48)
    PARTY_HOOK(0x2FC6D0,Access6d0,orig6d0,0x85,0xd2,0x78,0x11,0x3b,0x11,0x7d,0x0d)
    PARTY_HOOK(0x2FC6F0,Access6f0,orig6f0,0x48,0x63,0xc2,0x48,0xc1,0xe0,0x05,0x0f)
    PARTY_HOOK(0x2FC700,Access700,orig700,0x8b,0x01,0xc3,0xcc,0xcc)
    PARTY_HOOK(0x2FC710,Access710,orig710,0x48,0x63,0xc2,0x48,0xff,0xc0,0x48,0xc1)
    PARTY_HOOK(0x2FC720,Access720,orig720,0x4c,0x63,0x19,0x33,0xc0,0x45,0x85,0xdb)
    PARTY_HOOK(0x2FC960,Access960,orig960,0x48,0x63,0xc2,0x48,0xc1,0xe0,0x05,0x48)
    PARTY_HOOK(0x34FF50,BuildPicker,origPicker,0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x6c)
    PARTY_HOOK(0x34C770,BuildItemList,origBuildItems,0x40,0x53,0x56,0x57,0x41,0x54,0x41,0x56)
    PARTY_HOOK(0x3A14E0,GetRecord,origRecord,0x40,0x53,0x48,0x83,0xec,0x20,0x48,0x8b)
    PARTY_HOOK(0x3C4720,GetStock,origStock,0x48,0x83,0xec,0x28,0xe8,0x77,0xf2,0x01)
    PARTY_HOOK(0x3C3D00,CanUseItem,origCanUse,0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x6c)
    PARTY_HOOK(0x354EA0,ChangeGear,origEquip,0x48,0x89,0x5c,0x24,0x10,0x48,0x89,0x6c)
    PARTY_HOOK(0x354D40,ChangeArmor,origArmor,0x48,0x89,0x5c,0x24,0x08,0x57,0x48,0x83)
    PARTY_HOOK(0x354CC0,ChangeAccessory,origAccessory,0x48,0x89,0x5c,0x24,0x08,0x57,0x48,0x83)
    PARTY_HOOK(0x355370,ChangeWeapon,origWeapon,0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x74)
    PARTY_HOOK(0x355200,ChangeFormWeapon,origFormWeapon,0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x74)
    PARTY_HOOK(0x2FC630,FormWeaponOf,origFormOf,0x40,0x53,0x48,0x83,0xec,0x20,0x8b,0xd9)
    PARTY_HOOK(0x3C49C0,RemoveInventory,origRemoveStock,0x40,0x53,0x48,0x83,0xec,0x20,0x8b,0xd9)
    PARTY_HOOK(0x36AFA0,QueueReload,origReload,0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x6c)
    PARTY_HOOK(0x2FC760,RefreshRows,origRefresh,0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x6c)
    PARTY_HOOK(0x2F6240,CommitMenuState,origCommitState,0x8b,0x05,0x92,0xd3,0x44,0x00,0x89,0x05)
    PARTY_HOOK(0x2F6520,SetMenuState,origSetState,0x89,0x0d,0x26,0x81,0x8f,0x00,0xc7,0x05)
    // the main page's four cards (not needed for the Equipment view: a failure leaves the main page as it is)
    {
        bool cards=true;
        constexpr std::uint8_t builder[]{0x48,0x8b,0xc4,0x53,0x55,0x48,0x83,0xec};
        constexpr std::uint8_t setter[]{0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x6c};
        constexpr std::uint8_t face[]{0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x6c};
        constexpr std::uint8_t hasCard[]{0x48,0x83,0xec,0x28,0x48,0x63,0xc2,0x48};
        constexpr std::uint8_t limit1[]{0xb8,0x03,0x00,0x00,0x00};
        constexpr std::uint8_t limit2[]{0x83,0xff,0x03,0x0f,0x84};
        cards= kh2coop::ExeCodeIs(0x30650A, limit1, sizeof(limit1)) &&
              kh2coop::ExeCodeIs(0x306530, limit2, sizeof(limit2));
        cards=cards && Install(0x2FC5B0,face,FaceOf,origFace,"party view FaceOf");
        cards=cards && Install(0x2FC920,hasCard,HasCard,origHasCard,"party view HasCard");
        cards=cards && Install(0x2FEB20,setter,SetCard,origCard,"party view SetCard");
        // four cards need the bigger model pool: without it, no fourth card
        cards=cards && RegisterHeapMakerAdjuster(AdjustMenuPool);  // the shared hook on exe+0x19C3A0 (model_heap_grow.cpp)
        cards=cards && Install(0x306400,builder,BuildCards,origCards,"party view BuildCards");
        // cards 5 to 7: the second pane goes with the game's (ClearPane); the HP / MP blocks may wait for a closed menu
        constexpr std::uint8_t clear[]{0x40,0x56,0x48,0x83,0xEC,0x40,0x80,0xB9,0xF0,0x18,0x00,0x00,0x00};
        paneHooked=cards && Install(0x2FEF00,clear,ClearPane,origClear,"party view ClearPane (the second card pane)");
        constexpr std::uint8_t blockBuild[]{0x44,0x89,0x44,0x24,0x18,0x53,0x55,0x56,0x57};
        paneHooked=paneHooked && Install(0x367B50,blockBuild,BuildBlocks,origBlocks,"party view BuildBlocks (seven blocks in the screen)");
        sevenCards=paneHooked && SevenBlocks();
        LogLine("party menu: the main page's cards %s",!cards?"stay the game's own (a hook or a limit didn't match)":
            sevenCards?"show the other players and both companions (up to eight cards)":
            paneHooked && blocks==Blocks::kNotYet?"show the other players (eight cards once no menu is open)":
            "show the other players (up to four cards)");
    }
#undef PARTY_HOOK
    online=experimental=ok;
    LogLine("party menu: the other players' equipment view %s (Items / Equipment picker; the host may change it, the others only see it)",ok?"on":"off after a hook failure");
}
bool PartyMenuBlockLocalInventory(std::uintptr_t caller,unsigned item) {
    if(caller<0x34B000 || caller>=0x35A000 || !RemoteSelected())return false;
    LogLine("party menu: blocked unexpected local stock return during remote edit item=%u",item);
    return true;
}
int PartyMenuMainCards(PartyMenuCard* out,int capacity) {
    if(!MainActive() || !cardCount)return 0;
    const Beside at(cardCount);
    int n=0;
    for(std::size_t i=0;i<cardCount && i<virtualRows.size() && n<capacity;++i){
        const int player=static_cast<int>(virtualRows[i].player)-1;
        out[n++]=IsBeside(cardCount)?PartyMenuCard{player,at.X(i,0),at.Y(kNameY),at.scale}
                                    :PartyMenuCard{player,kNameX+BlockX(cardCount,i),kNameY,1.0f};
    }
    return n;
}
void PartyMenuBesideList(bool on){besideList=on;}
void PartyMenuFrame() {
    if(!experimental)return;
    if(pickerSession && *reinterpret_cast<const std::uint8_t*>(GameBase()+0x7435D0)==0xFF)LeavePicker(0);  // closed from the page
    if(paneHooked && !sevenCards && blocks==Blocks::kNotYet)sevenCards=SevenBlocks();  // once no menu is open
}
} // namespace kh2coop


