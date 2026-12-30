// The crash log's pause-state dump: the game's menu and pause state,
// read-only, for the lines that come before a failed command or menu row lookup.
#include "pause_context.hpp"
#include "common.hpp"
#include <windows.h>
#include <cstdint>
#include <cstring>

namespace kh2coop { namespace {
template<class T> T R(std::uintptr_t rva) { return *reinterpret_cast<const T*>(GameBase()+rva); }
// 0 title, 1 field, 2 a cutscene, 3 anything else (loading, a menu over nothing).
unsigned Phase() {
    if(R<int>(0xB65210)==3) return 2;
    if(R<unsigned char>(0x9BA8D0) && R<unsigned>(0x2A23598)>0 && R<std::uintptr_t>(0x2A171C8)) return 1;
    if(R<unsigned>(0x2A23598)==0 &&
       (R<std::uintptr_t>(0xB1D5D8) || R<unsigned char>(0x717008)==0xFF)) return 0;
    return 3;
}
// Pinned native pause/result update 31DD70 uses BEF528 (list) and BEF538
// (semantic short IDs). Retry/Quit call 3A3DD0 with IDs 3/4. Cup result menus
// reuse menu 08, so the byte alone cannot identify an injected combat pause.
constexpr unsigned kCupChoicePending=0x80000000u;
unsigned CupChoiceKey() {
    if(R<unsigned char>(0x7435D0)!=8 || R<unsigned char>(0x717008)!=6 || !R<unsigned>(0x2A23598))return 0;
    __try {
        const auto mission=R<std::uintptr_t>(0x2A0FF68);
        if(!mission)return 0;
        char name[33]{};std::memcpy(name,reinterpret_cast<const void*>(mission+0x40),32);
        if(!std::strstr(name,"HE_COL_"))return 0;
        const auto root=R<std::uintptr_t>(0xBEF528),items=R<std::uintptr_t>(0xBEF538);
        if(!root || !items)return kCupChoicePending;
        const int count=*reinterpret_cast<const short*>(root+0x16);
        if(count<1 || count>16)return kCupChoicePending;
        bool retry=false,quit=false,resume=false;unsigned hash=2166136261u;
        for(int i=0;i<count;++i){
            const auto id=reinterpret_cast<const unsigned short*>(items)[i];
            retry|=id==3;quit|=id==4;resume|=id==6;
            hash=(hash^id)*16777619u;
        }
        // A normal combat pause has Resume. Keep its existing pause pairing.
        if(resume || !retry || !quit)return 0;
        // 9006B0 remains set for the whole result dialog. Native 31DD70 reads
        // input in framework state 0; mode 1 is its interactive phase.
        if(R<unsigned>(0xBEE64C)!=0 || R<unsigned>(0xBEE650)!=1)return kCupChoicePending;
        for(const char* p=name;*p;++p)hash=(hash^static_cast<unsigned char>(*p))*16777619u;
        hash=(hash^R<unsigned char>(0x717009))*16777619u;
        for(unsigned i=0;i<3;++i)hash=(hash^R<unsigned short>(0x71700C+i*2))*16777619u;
        return kCupChoicePending | ((hash&0x7FFFFFFFu)?(hash&0x7FFFFFFFu):1u);
    } __except(EXCEPTION_EXECUTE_HANDLER){return kCupChoicePending;}
}
// The open choice dialog's key (a pause or result list), 0 when none is open.
unsigned ChoiceKey() {
    if(const auto cup=CupChoiceKey())return cup;
    __try {
        for(unsigned i=0;i<32;++i) {
            auto record=GameBase()+0xB656A0+i*16;
            auto task=*reinterpret_cast<const std::uintptr_t*>(record);
            if(!task || *reinterpret_cast<const std::uintptr_t*>(task)!=GameBase()+0x5C5280) continue;
            if(*reinterpret_cast<const std::uintptr_t*>(task+0x5C0) &&
               *reinterpret_cast<const unsigned*>(task+0xA0)==2) {
                unsigned key=*reinterpret_cast<const unsigned*>(record+8);
                return key ? key : 0xFFFFFFFF;
            }
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
    return 0;
}
}  // namespace

void LogPauseContext(const char* reason) {
    __try {
        LogLine("pause context: %s; phase %u world %02X/%02X menu %02X busy %u battle %u",
            reason,Phase(),R<unsigned char>(0x717008),R<unsigned char>(0x717009),
            R<unsigned char>(0x7435D0),R<unsigned char>(0x9006B0),R<unsigned>(0x2A11404));
        LogLine("menu lifecycle: choice_key=%#x camp_root=%p pause_root=%p pause_state=%u pause_mode=%u",
            ChoiceKey(),reinterpret_cast<void*>(R<std::uintptr_t>(0xBEECD8)),reinterpret_cast<void*>(R<std::uintptr_t>(0xBEF528)),
            R<unsigned>(0xBEE64C),R<unsigned>(0xBEE650));
        auto actual=R<std::uintptr_t>(0x2A171C8);
        LogLine("pause actors: actual %p current-player %p HP %u form %u",
            reinterpret_cast<void*>(actual),reinterpret_cast<void*>(R<std::uintptr_t>(0x2A105D0)),
            R<unsigned>(0x2A23598),R<unsigned char>(0x9ACDD4));
        if(actual) {
            LogLine("pause actor: command %#x flags %#x/%#x weapons %p/%p",
                *reinterpret_cast<const unsigned*>(actual+0xCF0),
                *reinterpret_cast<const unsigned*>(actual+0x120),*reinterpret_cast<const unsigned*>(actual+0x124),
                reinterpret_cast<void*>(*reinterpret_cast<const std::uintptr_t*>(actual+0xD60)),
                reinterpret_cast<void*>(*reinterpret_cast<const std::uintptr_t*>(actual+0xD68)));
            for(unsigned i=0;i<2;++i) {
                auto weapon=*reinterpret_cast<const std::uintptr_t*>(actual+0xD60+i*8);
                if(!weapon) continue;
                LogLine("pause weapon %u: actor %p owner %p group %d files %p/%p/%p motions %p",
                    i,reinterpret_cast<void*>(weapon),
                    reinterpret_cast<void*>(*reinterpret_cast<const std::uintptr_t*>(weapon+0xBF8)),
                    *reinterpret_cast<const int*>(weapon+0xC0C),
                    reinterpret_cast<void*>(*reinterpret_cast<const std::uintptr_t*>(weapon+0x920)),
                    reinterpret_cast<void*>(*reinterpret_cast<const std::uintptr_t*>(weapon+0x928)),
                    reinterpret_cast<void*>(*reinterpret_cast<const std::uintptr_t*>(weapon+0x930)),
                    reinterpret_cast<void*>(*reinterpret_cast<const std::uintptr_t*>(weapon+0x158)));
            }
        }
        auto input=R<std::uintptr_t>(0x79CF00);
        if(input) LogLine("pause input: count %d active %d",*reinterpret_cast<const int*>(input+0x14),
                      *reinterpret_cast<const int*>(input+0x129C));
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        LogLine("pause context: incomplete native data while collecting %s",reason);
    }
}
}  // namespace kh2coop
