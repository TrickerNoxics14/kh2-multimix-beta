// The title screen's co-op dialogs (the party lobby, CO-OP CONFIG, the Online pages) in the game's own list dialog:
// its record, labels and help line are written for the page, nothing new is allocated or drawn.
#include "native_config.hpp"
#include "button_signs.hpp"
#include "character_catalog.hpp"
#include "character_skin.hpp"
#include "lobby_page.hpp"
#include "common.hpp"
#include "coop_save.hpp"
#include "avatar_link.hpp"
#include "steam_link.hpp"
#include "lobby_orphan_rules.hpp"
#include "party_save.hpp"
#include "party_vote.hpp"
#include "pause_sync.hpp"
#include "party_link.hpp"
#include "party_looks_rules.hpp"
#include "session_cap_rules.hpp"
#include "capability_rules.hpp"
#include "name_tags.hpp"
#include "diag_hud.hpp"
#include "lan_find.hpp"
#include "title_button.hpp"
#include "coop_settings.hpp"
#include "coop_menu.hpp"
#include "live_menu.hpp"
#include "ready_menu.hpp"
#include "install_check.hpp"
#include "version.hpp"
#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace kh2coop { namespace {
constexpr unsigned kMessageBase=0x7D00,kMessages=73;
bool titleActive=false,titleReady=false;
int titleChoice=-1;unsigned titleCount=0,titleInitial=0;
void(__fastcall* realTitlePopulate)()=nullptr;
bool partyQueued=false,closeRequested=false,lobbyOpen=false;   // the party lobby dialog (title screen)
bool configQueued=false;                                        // CO-OP CONFIG: the player's own settings
std::uint32_t lobbySignature=0;
void(*lobbyRefresh)()=nullptr;
// An ONLINE page (lobby_page.hpp) and its own dialog, which takes the pad with its look hidden (PageDialog).
bool pageUp=false;                           // the page is on the screen
bool pageOwn=false;                          // the open dialog is the page's own, not another one over it
bool pageLost=false;                         // it could not be drawn any more: its dialog again, plain
int pageCursor=0;                            // the chosen row of its own dialog
bool(*pageDraw)()=nullptr;                   // what the page is made of now; false: it could not be drawn
int(*pageTakes)(coop_page::Button)=nullptr;  // the page moves its own hand: what the button does to its dialog (-1: nothing)
bool(*pageFollow)(std::uintptr_t)=nullptr;   // the page's frame step while any dialog is open; false: that dialog ends
void(*pageRefresh)()=nullptr;                // a dialog's own frame step while it is open (a search, a code, Party Options)
unsigned lobbyInfoMask=0;                    // the lobby's rows that only show information, a bit per row (confirming them does nothing)
bool(*inPlaceRow)(int)=nullptr;              // a page whose rows change in place: true when it handled the confirm (the dialog stays open)
constexpr int kDialogEnded=-3;               // TitleDialog: the game ended the dialog (a role started, a search is over)
bool endRequested=false;                     // end the open dialog at the next frame (TitleDialog returns kDialogEnded)
const char* titleSub="Co-op Config";
std::uint8_t messages[kMessages][240]{};
// A title dialog's rows: labels in messages 20.., help lines in 40.. (by the row's place in the page, its "logical"
// index). Up to kTitleRows rows; more than four are shown in two columns (TitleDialog).
constexpr unsigned kTitleRows=16,kLabelSlot=20,kHelpSlot=40;
constexpr int kListPerPage=7;  // a list's entries a page (friends, found parties), with its More row: 4 + 4
unsigned LabelSlot(unsigned row){return kLabelSlot+row;}
unsigned HelpSlot(unsigned row){return kHelpSlot+row;}
// Two columns: the game's list controller has a grid mode (exe+0x2F8A70: columns, rows; left / right move between the
// columns) whose index runs row by row: list item 2r + c.
// The page's rows read down the left column, then the right one: logical c * R + r, R = the rows of the left one.
unsigned gridRows=0;  // R while a two-column dialog is open, 0 for one column
unsigned LogicalOf(unsigned item){return gridRows?(item%2)*gridRows+item/2:item;}
unsigned ItemOf(unsigned row){return gridRows?(row<gridRows?2*row:2*(row-gridRows)+1):row;}
using Event=int(__fastcall*)(std::uintptr_t);
Event realEvent=nullptr;
template<class T>T R(std::uintptr_t rva){return *reinterpret_cast<const T*>(GameBase()+rva);}
template<class T>T Fn(std::uintptr_t rva){return reinterpret_cast<T>(GameBase()+rva);}
void Encode(const char* text,std::uint8_t* out,unsigned capacity){
    unsigned i=0,sign=0;for(;*text&&i+1<capacity;++i,++text){const char c=*text;
        if(const std::uint8_t button=ButtonSignAt(text,sign);button&&i+2<capacity){out[i]=kButtonSignByte;out[++i]=button;text+=sign-1;continue;}
        out[i]=c>='A'&&c<='Z'?std::uint8_t(c-'A'+0x2E):c>='a'&&c<='z'?std::uint8_t(c-'a'+0x9A):
            c>='0'&&c<='9'?std::uint8_t(c-'0'+0x90):c=='.'?0x4F:c=='-'?0x54:c=='/'?0x4B:c=='\n'?2:1;
    }out[i]=0;
}
void Text(unsigned index,const char* text){Encode(text,messages[index],sizeof(messages[index]));}
// A title dialog's help line is drawn as one line across the dialog box, and a long one runs past the box's edges: break
// it at spaces into lines of at most kHelpWidth characters with the game's line break (0x02).
constexpr unsigned kHelpWidth=48;
void HelpText(unsigned index,const char* text){
    Encode(text,messages[index],sizeof(messages[index]));
    std::uint8_t* m=messages[index];unsigned start=0,lastSpace=0;
    for(unsigned i=0;m[i];++i){
        if(m[i]==1)lastSpace=i;
        if(i-start>=kHelpWidth&&lastSpace>start){m[lastSpace]=2;start=lastSpace+1;}
    }
}
// How a choice goes on from a page of ours: over the page, to another page of ours, or away from them. It is known when
// the choice is made, a third of a second before the dialog is gone: so long the page has to leave (lobby_page.hpp).
enum PageGoes{kPageStays,kPageTurns,kPageCloses};
PageGoes(*pageGoes)(int choice)=nullptr;bool pageChosen=false;   // choice -1: Back
int DialogEvent(std::uintptr_t menu);
int __fastcall InputEvent(std::uintptr_t menu){
    const int event=DialogEvent(menu);
    if(event==-2&&pageOwn&&pageUp&&!pageChosen&&titleActive&&menu==R<std::uintptr_t>(0xB1D7E0)&&titleChoice>=-1){
        pageChosen=true;
        const PageGoes goes=closeRequested?kPageCloses:pageGoes?pageGoes(titleChoice):kPageStays;
        if(goes!=kPageStays)LobbyPageLeaves(goes==kPageCloses);
    }
    return event;
}
int DialogEvent(std::uintptr_t menu){
    const bool ours=pageTakes&&pageOwn&&pageUp&&titleActive&&menu==R<std::uintptr_t>(0xB1D7E0);
    int event=-1;
    if(titleActive||!CoopMenuTakes(menu,event))event=ours?pageTakes(MenuButton()):realEvent(menu);
    if(titleActive&&menu==R<std::uintptr_t>(0xB1D7E0)){
        // KH2COOP_VPAD_LOG=1 only: logs where the cursor is and every confirm.
        static const bool logDialogs=SettingInt("KH2COOP_VPAD_LOG",0)==1;
        if(logDialogs){static int lastRow=-99;const int row=Fn<int(__fastcall*)(std::uintptr_t)>(0x2F7FB0)(menu);
            if(row!=lastRow){LogLine("native title config: cursor %d",row>=0?static_cast<int>(LogicalOf(static_cast<unsigned>(row))):row);lastRow=row;}
            if(event>=0)LogLine("native title config: confirm on row %d",static_cast<int>(LogicalOf(static_cast<unsigned>(event))));}
        if(event>=0)event=static_cast<int>(LogicalOf(static_cast<unsigned>(event)));
        if(event>=0){
            if(inPlaceRow&&inPlaceRow(event))event=-1;                       // the row changed in place: the dialog stays open
            else if(lobbyOpen&&event<32&&((lobbyInfoMask>>event)&1u))event=-1;  // an information row: nothing to do, no close and reopen
            else{titleChoice=event;return -2;}
        }
        // The party asked for the title back. The request stays set until the outermost dialog is gone, so every nested
        // dialog (a settings page inside the settings) closes in turn and none reopens.
        if(closeRequested){titleChoice=-1;return -2;}
        if(lobbyOpen&&!NetLinkHasRole())endRequested=true;  // the host closed the party: before the page shows us as a host alone
        if(endRequested){endRequested=false;titleChoice=kDialogEnded;return -2;}
        if(pageFollow&&!pageFollow(menu))return -2;
        if(lobbyOpen&&lobbyRefresh)lobbyRefresh();  // the lobby's rows follow the party while the dialog is open
        else if(pageRefresh)pageRefresh();
        return event;
    }
    if(!titleActive)return CoopMenuAnswer(menu,PauseShareEvent(menu,PartyVoteEvent(menu,LiveMenuEvent(ReadyMenuEvent(menu,PartyNewGameEvent(menu,event))))));  // the NEW GAME screens follow the party (party_save.cpp); the menu before a fight waits for it (ready_menu.cpp); Skip, Game Over, Retry and Quit are votes (party_vote.cpp), Resume too (pause_sync.cpp)
    return event;
}
constexpr std::uintptr_t kTitleList=0xB1D7E0,kTitleFrame=0xB1D808;  // the dialog's list controller, its sprite slots
void TitleHelp();
// The game stacks its rows at x 0 from y -(h * n) / 2 (exe+0x2B8910); two columns: R rows, each column one sprite width
// (exe+0x192E00, 110: half a row bar) left or right of the middle, the bars at 0.9 of their size (+0x1D0, the 2D object's
// scale; their text keeps its size) so that two fit in the dialog box with every label inside its bar (at full size the
// columns overlap, at 0.8 the longest labels run past their bars).
constexpr float kColumnScale=0.9f;
void PlaceTitleColumns(){
    const std::uintptr_t list=R<std::uintptr_t>(kTitleList);
    if(!list)return;
    using ItemFn=std::uintptr_t(__fastcall*)(std::uintptr_t,int);
    const std::uintptr_t first=Fn<ItemFn>(0x2F7F30)(list,0);
    if(!first)return;
    const int h=Fn<int(__fastcall*)(std::uintptr_t)>(0x192DE0)(first+0x20);
    const int w=Fn<int(__fastcall*)(std::uintptr_t)>(0x192E00)(first+0x20);
    const int top=-(h*static_cast<int>(gridRows))/2;
    for(unsigned item=0;item<titleCount;++item){
        const std::uintptr_t sprite=Fn<ItemFn>(0x2F7F30)(list,static_cast<int>(item));
        if(!sprite)continue;
        Fn<void(__fastcall*)(std::uintptr_t,int,int)>(0x16B2A0)(sprite,(item%2)?w:-w,top+static_cast<int>(item/2)*h);
        *reinterpret_cast<float*>(sprite+0x1D0)=kColumnScale;
    }
    TitleHelp();
    static int logged=0;
    if(logged++<3)LogLine("native title config: two columns, %u rows a column (a row %d x %d)",gridRows,w,h);
}
// The help line under the list: the page's row under the cursor (exe+0x2B9180 and the end of exe+0x2B8910 read the
// game's record, by list item, which has room for four).
void TitleHelp(){
    const std::uintptr_t list=R<std::uintptr_t>(kTitleList),frame=R<std::uintptr_t>(kTitleFrame);
    if(!list||!frame)return;
    const int item=Fn<int(__fastcall*)(std::uintptr_t)>(0x2F7FB0)(list);
    if(item<0)return;
    const unsigned row=LogicalOf(static_cast<unsigned>(item));
    *reinterpret_cast<std::uint64_t*>(frame+0x638)=Fn<std::uint64_t(__fastcall*)(int)>(0x3AD9A0)(static_cast<int>(kMessageBase+HelpSlot(row)));
}
void(__fastcall* realTitleHelp)()=nullptr;
void __fastcall TitleHelpHook(){if(titleActive&&titleCount>4)TitleHelp();else realTitleHelp();}
void __fastcall TitlePopulate(){
    if(titleActive){
        *reinterpret_cast<unsigned*>(GameBase()+0xB1D810)=ItemOf(titleInitial);
        // two columns: the grid mode before the game places the cursor (exe+0x2F8C90 at the populate's end)
        if(gridRows){
            const std::uintptr_t list=R<std::uintptr_t>(kTitleList);
            Fn<void(__fastcall*)(std::uintptr_t,int,int)>(0x2F8A70)(list,2,static_cast<int>(gridRows));
            Fn<void(__fastcall*)(std::uintptr_t,int)>(0x2F8AA0)(list,1);  // the cursor wraps from row to row
        }
    }
    realTitlePopulate();
    if(titleActive&&gridRows)PlaceTitleColumns();
    else if(titleActive&&titleCount>4)TitleHelp();
}
bool WriteTitleTable(const void* data,std::size_t size=44){
    auto* dest=reinterpret_cast<void*>(GameBase()+0x5B8700);DWORD old=0,ignored=0;
    if(!VirtualProtect(dest,size,PAGE_READWRITE,&old))return false;
    std::memcpy(dest,data,size);return VirtualProtect(dest,size,old,&ignored)!=FALSE;
}
// exe+0x2B8520 makes the dialog's list with `mov edx, 4` (exe+0x2B85DF): its item arrays hold that many, and the
// rows are added with no check (exe+0x2F8AB0), so more rows need a bigger list.
bool SetTitleCapacity(unsigned items){
    auto* at=reinterpret_cast<std::uint8_t*>(GameBase()+0x2B85DF);
    if(at[0]!=0xBA)return false;
    std::uint32_t now=0;std::memcpy(&now,at+1,4);
    if(now!=4&&now!=kTitleRows)return false;
    DWORD old=0,ignored=0;
    if(!VirtualProtect(at+1,4,PAGE_EXECUTE_READWRITE,&old))return false;
    std::memcpy(at+1,&items,4);FlushInstructionCache(GetCurrentProcess(),at+1,4);
    return VirtualProtect(at+1,4,old,&ignored)!=FALSE;
}
// One title-screen list dialog: up to four rows, each with its own help line (the line under the list follows the
// cursor). Returns the chosen row, or -1 for Back.
struct DialogRow {char label[96];char help[160];};
int TitleDialog(void* task,const char* heading,const DialogRow* rows,unsigned count,unsigned initial){
    if(closeRequested){titleChoice=-1;return -1;}  // the party wants the title back: do not open another dialog
    endRequested=false;
    count=std::min(count,kTitleRows);
    if(!count){titleChoice=-1;return -1;}
    // The game's record for this dialog (exe+0x5B8700, type 0): u16 count, the heading's message, then the rows'
    // labels from +0xC, by list item (and four help ids from +0x1C, which TitleHelp replaces when there are more rows).
    // More than four labels reach into type 1's record (+0x2C..+0x58), so the whole 0x58 bytes are put back after.
    gridRows=count>4&&!(pageOwn&&pageUp)?(count+1)/2:0;   // a page shows its rows itself, one under another
    unsigned record[22]{};record[0]=count;record[1]=kMessageBase;
    Text(0,heading);Text(5,"");Text(6,titleSub);
    for(unsigned i=0;i<count;++i){Text(LabelSlot(i),rows[i].label);HelpText(HelpSlot(i),rows[i].help);}
    for(unsigned item=0;item<count;++item)record[3+item]=kMessageBase+LabelSlot(LogicalOf(item));
    if(count<=4)for(unsigned i=0;i<count;++i)record[7+i]=kMessageBase+HelpSlot(i);
    unsigned saved[22]{};std::memcpy(saved,reinterpret_cast<const void*>(GameBase()+0x5B8700),sizeof(saved));
    if(!WriteTitleTable(record,count>4?sizeof(record):44)){gridRows=0;return -1;}
    // the list holds four items (exe+0x2B8520 makes it with capacity 4, exe+0x2B85E0): more for this dialog only
    const bool wide=count>4&&SetTitleCapacity(kTitleRows);
    if(count>4&&!wide){WriteTitleTable(saved,sizeof(saved));gridRows=0;return -1;}
    titleInitial=std::min(initial,count-1);titleCount=count;titleChoice=-1;
    LogLine("native title config: dialog %s, %u choices%s",heading,count,gridRows?" (two columns)":"");
    Fn<bool(__fastcall*)(void*)>(0x2B7420)(task); // owns allocation, yielding, animation and cleanup
    if(wide)SetTitleCapacity(4);
    if(count>4)WriteTitleTable(saved,sizeof(saved));
    gridRows=0;
    LogLine("native title config: dialog returned choice %d",titleChoice);
    return titleChoice;
}
void Set(DialogRow& row,const char* label,const char* help){
    std::snprintf(row.label,sizeof(row.label),"%s",label);std::snprintf(row.help,sizeof(row.help),"%s",help);
}
// ---- A page of ours with its own dialog. OpenPage puts the page up (pageUp says whether it is: the rows can differ),
// PageDialog runs the dialog. The page stays while other dialogs open over it, until another OpenPage or ClosePage. ----
constexpr int kPageLost=-4;   // PageDialog: the page went away under the dialog; open it again (the plain dialog then)
bool PageStep(std::uintptr_t menu){
    if(pageOwn){const int row=Fn<int(__fastcall*)(std::uintptr_t)>(0x2F7FB0)(menu);if(row>=0)pageCursor=row;}
    if(pageDraw())return true;
    pageUp=false;pageFollow=nullptr;pageLost=pageOwn;titleChoice=-1;
    return !pageOwn;
}
void OpenPage(bool(*draw)(),int at){pageDraw=draw;pageCursor=at;LobbyPageStays();pageUp=LobbyPageReady()&&draw();pageFollow=pageUp?&PageStep:nullptr;}
void ClosePage(void* task){
    pageUp=false;pageFollow=nullptr;pageDraw=nullptr;
    LobbyPageLeaves(true);
    for(int frame=0;frame<60&&LobbyPageLeaving();++frame)Fn<void(__fastcall*)(void*,int)>(0x150060)(task,0);   // as the game's dialog waits for its own
    LobbyPageClose();
}
int PageDialog(void* task,const char* heading,const DialogRow* rows,unsigned count,int at,PageGoes(*goes)(int)){
    pageOwn=true;pageChosen=false;pageGoes=goes;LobbyPageHidesDialog(pageUp);
    const int choice=TitleDialog(task,heading,rows,count,static_cast<unsigned>(at));
    pageOwn=false;pageGoes=nullptr;LobbyPageHidesDialog(false);
    if(!pageLost)return choice;
    pageLost=false;return closeRequested?-1:kPageLost;
}
} // namespace
void NativeConfigEncode(const char* text,std::uint8_t* out,unsigned capacity){Encode(text,out,capacity);}
const std::uint8_t* NativeConfigMessage(int id){if(titleActive&&id==0xC32E)return messages[6];
    return titleActive&&id>=static_cast<int>(kMessageBase)&&id<static_cast<int>(kMessageBase+kMessages)?messages[id-kMessageBase]:nullptr;}
// The title's list dialogs (the party lobby, CO-OP CONFIG, the Online pages): hook just what they need (their list
// events, labels and help line).
void InitTitleDialogsOnly(){
    CoopMenuInit();  // the pause menu's Co-op
    const std::uint8_t event[]{0x40,0x55,0x53,0x48,0x8D,0x6C,0x24,0xB1,0x48,0x81,0xEC,0x98,0x00,0x00,0x00,0x48};
    const std::uint8_t titleBytes[]{0x48,0x89,0x5C,0x24,0x18,0x55,0x56,0x57,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57};
    const std::uint8_t modalBytes[]{0x40,0x55,0x48,0x83,0xEC,0x30,0x48,0x89,0x5C,0x24,0x40,0x48,0x8B,0xD9,0x4C,0x89};
    const std::uint8_t helpBytes[]{0x40,0x53,0x48,0x83,0xEC,0x20,0x48,0x8B,0x0D,0x7B,0x46,0x86,0x00};
    if(!kh2coop::ExeCodeIs(0x2F9440, event, sizeof(event))|| !kh2coop::ExeCodeIs(0x2B8910, titleBytes, sizeof(titleBytes))|| !kh2coop::ExeCodeIs(0x2B7420, modalBytes, sizeof(modalBytes))){
        LogLine("native title dialogs: the game code differs; the party lobby falls back to the overlay");return;}
    titleReady=InstallHookAlways(0x2F9440,event,sizeof(event),reinterpret_cast<void*>(InputEvent),reinterpret_cast<void**>(&realEvent),"title dialog list events")&&
        InstallHookAlways(0x2B8910,titleBytes,sizeof(titleBytes),reinterpret_cast<void*>(TitlePopulate),reinterpret_cast<void**>(&realTitlePopulate),"title dialog labels")&&
        InstallHookAlways(0x2B9180,helpBytes,sizeof(helpBytes),reinterpret_cast<void*>(TitleHelpHook),reinterpret_cast<void**>(&realTitleHelp),"title dialog help line");
    LogLine("native title dialogs: %s",titleReady?"ready (the party lobby is a real title screen dialog)":"hooks failed; the party lobby falls back to the overlay");
}
void NativeConfigInit(){InitTitleDialogsOnly();}
// A name the menu font can show: letters, digits, dots, dashes, slashes and spaces (anything else prints blank).
// A name with nothing showable becomes "<fallback> <number>".
void MenuSafe(const char* name,char* out,unsigned size,unsigned number,const char* fallback){
    unsigned n=0;bool ink=false;
    for(unsigned i=0;name[i]&&n+1<size&&n<22;++i){
        const unsigned char c=static_cast<unsigned char>(name[i]);
        const bool ok=(c>='A'&&c<='Z')||(c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='.'||c=='-'||c=='/';
        if(ok){out[n++]=static_cast<char>(c);ink=true;}
        else if(n&&out[n-1]!=' ')out[n++]=' ';
    }
    while(n&&out[n-1]==' ')--n;
    out[n]=0;
    if(!ink)std::snprintf(out,size,"%s %u",fallback,number);
}
// ---- The online party's lobby: one title-screen list dialog that follows the party live ----
// Host:   Invite a Friend, Load a Save, New Game, Change Character, then the party (who is here, what they do; it opens Party Options).
// Friend: Join the Host, Change Character, Leave the Party, then two rows that only tell something: the host, and what is happening.
// Back is the cancel button. With the lobby's page up (lobby_page.hpp) the page tells those things, and the friend's list
// ends after its three choices.
enum HostRow{kInvite,kLoad,kNewGame,kCharacter,kParty};
enum FriendRow{kJoin,kMyCharacter,kLeave,kHostIs,kStatus};
constexpr unsigned kLobbyRows=5;
// Text rules of the menu font: letters, digits, dots, dashes, slashes and spaces only (names go through MenuSafe).
// The cause of a failed load as a menu-safe sentence part: the kind's text, else the view's own short cause.
const char* FailCause(const PartyView& v,bool forLeader){
    const char* text=v.failKind!=PartyFail::kNone?PartyFailText(v.failKind,forLeader):nullptr;
    if(text&&text[0])return text;
    return v.failText[0]?v.failText:"Something went wrong";
}
bool JoinOpensList(const PartyView& v){return v.stage==2||(v.stage==4&&v.saveHere);}  // Join opens the save list now
void PartyLobbyRows(DialogRow (&rows)[kLobbyRows],unsigned& count){
    PartyView v;PartyGetView(v);count=pageUp&&!v.leader?3u:kLobbyRows;
    char line[96],help[112];
    Set(rows[v.leader?static_cast<int>(kCharacter):static_cast<int>(kMyCharacter)],"Change Character","Pick who you play as. Everyone in the party sees it.");
    lobbyInfoMask=v.leader?0u:1u<<kHostIs|1u<<kStatus;
    char peer[40],other1[40],other2[40];
    MenuSafe(v.peerName,peer,sizeof(peer),v.leader?2u:1u,"Player");
    MenuSafe(v.more[0].name,other1,sizeof(other1),3,"Player");MenuSafe(v.more[1].name,other2,sizeof(other2),4,"Player");
    if(v.leader){
        if(!v.linked&&v.invited){char who[40];MenuSafe(v.inviteName,who,sizeof(who),1);std::snprintf(line,sizeof(line),"Waiting for %s",who);
            Set(rows[kParty],line,"Invite sent. They accept it in the Steam chat or with Join Game.");}
        else if(!v.linked){
            // Steam: the lobby code too (steam_link.hpp), for a friend who isn't on the Steam friends list or a second
            // game on the friend's PC; they type it in Enter a Code.
            char code[8]{};
            const bool failed=v.steam&&SteamPartyLobbyFailed();
            const bool haveCode=v.steam&&!failed&&SteamPartyLobbyCode(code,sizeof(code));
            if(haveCode)std::snprintf(line,sizeof(line),"Party - Only You - Code %s",code);
            else std::snprintf(line,sizeof(line),"Party - Only You");
            Set(rows[kParty],line,lobby_orphan::OnlyYouHelp(v.steam,failed,haveCode,SteamPartyPublic()));
        }
        else if(v.buildMismatch){std::snprintf(line,sizeof(line),"Party - %s Has Another Version",peer);Set(rows[kParty],line,SameVersionAdvice());}
        else if(v.friends>1){   // the online party of 3 to 6: the other players, what each one does
            auto what=[](std::uint8_t state,bool mismatch){return mismatch?"has another version.":state<=1?"is ready.":
                state==2?"is loading.":state==3?"is playing.":state==5?"plays alone.":"is starting up.";};
            auto brief=[](std::uint8_t state,bool mismatch){return mismatch?"another version":state<=1?"ready":
                state==2?"loading":state==3?"playing":state==5?"alone":"starting up";};
            std::snprintf(line,sizeof(line),"Party - %d Players",v.friends+1);
            if(v.friends==2)std::snprintf(help,sizeof(help),"%s %s %s %s",peer,what(v.peerState,false),other1,what(v.more[0].state,v.more[0].mismatch));
            else if(v.friends>=5){   // six players: five names grouped by what they do ("Ready - Ann / Bob. Loading - Cy."), 112 bytes
                char names[5][9];const char* states[5];
                MenuSafe(v.peerName,names[0],sizeof(names[0]),2,"Player");states[0]=brief(v.peerState,false);
                for(int i=0;i<4;++i){MenuSafe(v.more[i].name,names[i+1],sizeof(names[i+1]),static_cast<unsigned>(i+3),"Player");
                    states[i+1]=brief(v.more[i].state,v.more[i].mismatch);}
                std::size_t at=0;help[0]=0;bool done[5]{};
                for(int i=0;i<5&&at<sizeof(help);++i){
                    if(done[i])continue;
                    char label[24];std::snprintf(label,sizeof(label),"%s",states[i]);
                    if(label[0]>='a'&&label[0]<='z')label[0]=static_cast<char>(label[0]-'a'+'A');
                    int n=std::snprintf(help+at,sizeof(help)-at,"%s%s -",at?" ":"",label);
                    at=n>0?(std::min)(sizeof(help)-1,at+static_cast<std::size_t>(n)):at;
                    for(int j=i;j<5&&at<sizeof(help);++j){
                        if(done[j]||std::strcmp(states[j],states[i])!=0)continue;
                        n=std::snprintf(help+at,sizeof(help)-at,"%s %s",j==i?"":" /",names[j]);done[j]=true;
                        at=n>0?(std::min)(sizeof(help)-1,at+static_cast<std::size_t>(n)):at;}
                    if(at+1<sizeof(help)){help[at++]='.';help[at]=0;}}}
            else if(v.friends>=4){   // a full party of five: four names plus states in 112 bytes (4 x 26 at most): 8-letter names
                char s1[9],s2[9],s3[9],s4[9];
                MenuSafe(v.peerName,s1,sizeof(s1),2,"Player");MenuSafe(v.more[0].name,s2,sizeof(s2),3,"Player");
                MenuSafe(v.more[1].name,s3,sizeof(s3),4,"Player");MenuSafe(v.more[2].name,s4,sizeof(s4),5,"Player");
                std::snprintf(help,sizeof(help),"%s %s. %s %s. %s %s. %s %s.",s1,brief(v.peerState,false),s2,
                    brief(v.more[0].state,v.more[0].mismatch),s3,brief(v.more[1].state,v.more[1].mismatch),
                    s4,brief(v.more[2].state,v.more[2].mismatch));}
            else{   // three names plus states must fit the help line: short names here
                char s1[13],s2[13],s3[13];
                MenuSafe(v.peerName,s1,sizeof(s1),2,"Player");MenuSafe(v.more[0].name,s2,sizeof(s2),3,"Player");MenuSafe(v.more[1].name,s3,sizeof(s3),4,"Player");
                std::snprintf(help,sizeof(help),"%s %s. %s %s. %s %s.",s1,brief(v.peerState,false),s2,
                    brief(v.more[0].state,v.more[0].mismatch),s3,brief(v.more[1].state,v.more[1].mismatch));}
            Set(rows[kParty],line,help);
        }
        else{
            std::snprintf(line,sizeof(line),"Party - You and %s",peer);
            const char* what=v.peerState<=1?"is ready at the title screen.":v.peerState==2?"is loading a game.":
                v.peerState==3?"is already playing. They can join from ONLINE.":v.peerState==5?"plays alone.":"is starting up.";
            std::snprintf(help,sizeof(help),"%s %s",peer,what);Set(rows[kParty],line,help);
        }
        // The party row opens the party options (the lobby kind, leaving): say so where the line has room.
        if(std::strlen(rows[kParty].help)+24<sizeof(rows[kParty].help))strcat_s(rows[kParty].help," Press here for options.");
        Set(rows[kInvite],"Invite a Friend",v.steam?"Pick a friend. They get the invite in the Steam chat.":"Not needed on the network. Players find your party in their list.");
        if(v.failed){char failWho[40];MenuSafe(v.failName,failWho,sizeof(failWho),2,"Player");
            std::snprintf(help,sizeof(help),"%s could not load your save. %s.",failWho,FailCause(v,true));
            Set(rows[kLoad],"Load a Save for the Party",help);}
        else Set(rows[kLoad],v.sending?"Sending Your Save...":"Load a Save for the Party",
                 v.linked&&!v.buildMismatch&&v.peerState<=1?"Pick a save. Everyone in the party loads it with you.":"Pick a save. Players who join later can load it too.");
        // Back is the cancel button, as on the game's own title dialogs.
        Set(rows[kNewGame],"New Game for the Party",v.linked&&!v.buildMismatch&&v.peerState<=1?
            "Start from the very beginning. Everyone in the party plays the prologue with you.":
            "Start from the very beginning. Others can join while you play.");
    }else{
        static bool saidLost=false;  // once: with the page up this runs every frame
        const bool rejoinLost=!v.linked&&NetLinkRejoinNotFound();
        if(rejoinLost&&!saidLost)LogLine("native title config: rejoin: the leader is not heard");
        saidLost=rejoinLost;
        if(NetLinkPartyFull()){const lobby_orphan::RowText full=lobby_orphan::FullText(NetLinkFullSize(),NetLinkHostIsBeta());
            Set(rows[kHostIs],full.label,full.help);}
        else if(NetLinkHostHasOtherBuild())Set(rows[kHostIs],"The Host Has Another Version",SameVersionAdvice());
        else if(rejoinLost)Set(rows[kHostIs],"Looking for the Host","No party found. The host is not playing or closed that party.");
        else if((!v.linked||!v.peerLeader)&&v.steam){const lobby_orphan::RowText way=lobby_orphan::SearchText(SteamPartySearch());Set(rows[kHostIs],way.label,way.help);}
        else if(!v.linked||!v.peerLeader)Set(rows[kHostIs],"Looking for the Host","Waiting for the host to answer. Allow KH2 in the Windows firewall on both PCs.");
        else if(v.buildMismatch)Set(rows[kHostIs],"The Host Has Another Version",SameVersionAdvice());
        else{const char* tag=(!EditionIsBeta()&&NetLinkHostIsBeta())?" - Beta":(EditionIsBeta()&&NetLinkPeerEdition(0)==capability::kEditionFull)?" - Full":"";
            std::snprintf(line,sizeof(line),"Host - %s%s",peer,tag);Set(rows[kHostIs],line,"Everyone plays the host save. You need no save of your own.");}
        const char* status=v.stage==1?"Receiving the Host Save":v.stage==2?"The Host Save Is Here":v.stage==3?"Loading the Host Save":
            v.stage==4?"Could Not Load by Itself":v.stage==5?"Following the Host Into a New Game":
            (v.linked&&v.peerLeader&&v.peerState==3)?"The Host Is Already Playing":"Waiting for the Host";
        if(v.stage==4&&!v.saveHere)std::snprintf(help,sizeof(help),"%s. You can join while the host plays.",FailCause(v,false));
        else if(v.stage==4)std::snprintf(help,sizeof(help),"%s. Choose Join the Host to open the save list.",FailCause(v,false));
        else if(v.stage==5)std::snprintf(help,sizeof(help),"%s","The host chose a new game. Your game follows them into the prologue.");
        else if(v.stage==1)std::snprintf(help,sizeof(help),"%d percent. You join as soon as it is here.",v.percent);
        else if(v.linked&&v.peerLeader&&v.peerState==5){status="The Host Plays Alone";std::snprintf(help,sizeof(help),"%s","You can join once they are back at the title.");}
        else if(const char* why=PartyJoinStatusText()){status="Waiting to Join";std::snprintf(help,sizeof(help),"%s",why);}
        else std::snprintf(help,sizeof(help),"%s","The host picks a save for the party. You are taken into the same game.");
        Set(rows[kStatus],status,help);
        Set(rows[kJoin],"Join the Host",JoinOpensList(v)?"Open the host save and load it.":
            v.stage==4?"You can join while the host plays.":
            v.peerState==3?"Asks the host to let you into the game.":
            v.peerState==5?"The host plays alone. You can join once they are back at the title.":"Works when the host is already playing.");
        Set(rows[kLeave],"Leave the Party","Back to the Online menu to host or join another party. Back keeps you in this one.");
    }
}
// The lobby's page: the same party, choices and advice as the rows, laid out as the game's main menu.
void AddLines(std::vector<std::string>& out,const char* text){CoopAddLines(out,text);}
// Who is here, on their pillars. The name of a player with another version, if there is one (in `who`).
const char* PartyOnPage(const PartyView& v,lobby_page::Page& page,unsigned (&looks)[kPartyPlayerCount],char (&who)[40]){
    const char* otherVersion=nullptr;
    for(unsigned id=0;id<kPartyPlayerCount;++id){
        const PartyView::Place& p=v.places[id];if(!p.seat.here)continue;
        char name[40];MenuSafe(p.name,name,sizeof(name),id+1);
        if(!p.self&&p.seat.mismatch&&!otherVersion){std::snprintf(who,sizeof(who),"%s",name);otherVersion=who;}
        looks[page.players.size()]=p.look;page.numbers.push_back(static_cast<int>(id));
        const char* state=lobby_party::StateText(p.seat);
        page.players.push_back({name,state,NameTagsPlayerColor(id)|0x80000000u,!std::strcmp(state,"Ready"),p.seat.host});
    }
    return otherVersion;
}
bool DrawLobby(){
    PartyView v;PartyGetView(v);
    DialogRow rows[kLobbyRows]{};unsigned count=0;PartyLobbyRows(rows,count);
    lobby_page::Page page;unsigned looks[kPartyPlayerCount]{};
    char text[160],who[40];
    const char* const otherVersion=PartyOnPage(v,page,looks,who);
    const std::size_t here=page.players.size();
    page.cursor=pageCursor;
    const char* help="";
    if(v.leader){
        const bool failed=v.steam&&SteamPartyLobbyFailed();char code[8]{};
        if(v.steam&&!failed&&SteamPartyLobbyCode(code,sizeof(code)))page.code=code;
        page.buttons={{"Invite a Friend"},{"Load a Save"},{"New Game"},{"Change Character"},{"Party Options"}};
        if(v.sending)page.line="Sending Your Save";
        else if(!v.linked&&v.invited)page.line=rows[kParty].label;       // Waiting for <name>
        else page.line=std::to_string(here)+(here==1?" Player":" Players");
        if(otherVersion){std::snprintf(text,sizeof(text),"%s has another version. %s",otherVersion,SameVersionAdvice());AddLines(page.notice,text);}
        else if(v.failed)AddLines(page.notice,rows[kLoad].help);         // <name> could not load your save
        else if(!v.linked&&(failed||!v.steam))AddLines(page.notice,lobby_orphan::OnlyYouHelp(v.steam,failed,false,false));
        help=pageCursor==kInvite?(v.steam?"Invite a friend on Steam or tell them the party code.":"Not needed on the network. Players find your party in their list."):
            pageCursor==kLoad?"Pick a save. Everyone in the party loads it with you.":
            pageCursor==kCharacter?"Pick who you play as. Everyone here sees you change.":
            pageCursor==kNewGame?"Start a new game. Everyone in the party starts it with you.":
            v.steam?"Change the party limit, make it private or public or leave it.":"Change the party limit or leave the party.";
    }else{
        const bool found=v.linked&&v.peerLeader&&!v.buildMismatch&&!NetLinkPartyFull()&&!NetLinkHostHasOtherBuild();
        const bool lit=JoinOpensList(v)||(found&&v.peerState==3);
        page.buttons={{"Join the Host",!lit},{"Change Character"},{"Leave the Party"}};
        page.line=found?rows[kStatus].label:rows[kHostIs].label;
        if(!found)AddLines(page.notice,rows[kHostIs].help);
        else if(v.stage||PartyJoinStatusText())AddLines(page.notice,rows[kStatus].help);
        help=pageCursor==kMyCharacter?"Pick who you play as. Everyone here sees you change.":pageCursor==kLeave?"Leave this party. The others stay together.":JoinOpensList(v)?"Open the host save and load it.":
            lit?"The host is already playing. Join the game now.":found&&v.peerState==5?"The host plays alone. You can join once they are back at the title.":found?"The host picks a save and everyone goes in together. You can just wait here.":"";
    }
    AddLines(page.help,help);
    return LobbyPageShow(page,looks);
}
// The lobby's Change Character: the same page with the characters in place of the choices, so everybody can be seen. A pick
// is worn at once on the pillar (the party's state packet tells the others) and in the game from the first room on.
unsigned characterOf[kCharacterCount]{};unsigned characters=0;
void ListCharacters(){characters=0;for(unsigned c=0;c<kCharacterCount;++c)if(CharacterSkinInstalled(c))characterOf[characters++]=c;}
const char* CharacterHelp(int row){
    if(row<0||row>=static_cast<int>(characters))return "";
    return characterOf[row]==CharacterSkinNextOwnLook()?"This is you now.":"Play as this character. Everyone here sees you change.";
}
bool DrawCharacters(){
    PartyView v;PartyGetView(v);
    lobby_page::Page page;unsigned looks[kPartyPlayerCount]{};char who[40];
    PartyOnPage(v,page,looks,who);
    page.cursor=pageCursor;page.line="Change Character";
    for(unsigned i=0;i<characters;++i)page.buttons.push_back({kCharacters[characterOf[i]].label});
    AddLines(page.help,CharacterHelp(pageCursor));
    page.hints={{"[Confirm]","Change"},{"[Back]","Back"}};
    return LobbyPageShow(page,looks);
}
bool PickCharacter(int row){   // the list stays open: they see it happen, and can pick again
    if(row<0||row>=static_cast<int>(characters))return false;
    if(characterOf[row]!=CharacterSkinNextOwnLook()&&!CharacterSkinSetOwnLook(characterOf[row]))LogLine("native title config: %s can't be worn",kCharacters[characterOf[row]].id);
    for(unsigned i=0;i<characters;++i)HelpText(HelpSlot(i),CharacterHelp(static_cast<int>(i)));
    return true;
}
void ChangeCharacter(void* task){
    ListCharacters();
    if(!characters)return;
    int at=0;for(unsigned i=0;i<characters;++i)if(characterOf[i]==CharacterSkinNextOwnLook())at=static_cast<int>(i);
    void(*const refresh)()=lobbyRefresh;lobbyRefresh=nullptr;lobbyInfoMask=0;inPlaceRow=&PickCharacter;
    do{
        OpenPage(&DrawCharacters,at);
        DialogRow rows[kCharacterCount]{};static_assert(kCharacterCount<=kTitleRows);
        for(unsigned i=0;i<characters;++i)Set(rows[i],kCharacters[characterOf[i]].label,CharacterHelp(static_cast<int>(i)));
        lobbyOpen=true;
        at=PageDialog(task,"Change Character",rows,characters,at,nullptr);
        lobbyOpen=false;
    }while(at==kPageLost&&!closeRequested);
    inPlaceRow=nullptr;lobbyRefresh=refresh;
}
// The leader's Invite a friend: the Steam friends who are online, seven to a page (two columns with the last row);
// choosing one sends the Steam invitation
// (the friend accepts it in the Steam chat and their game joins this one).
void InviteFriends(void* task){
    PartyFriend list[64];const int total=PartyInviteList(list,64);
    if(total<=0)return;   // PartyInviteList said why
    const char* const savedSub=titleSub;titleSub="Invite a Friend";
    constexpr int perPage=kListPerPage;const int pages=(total+perPage-1)/perPage;
    int shown=0,at=0;bool sent=false;
    while(!sent){
        DialogRow rows[kListPerPage+1]{};unsigned count=0;
        for(int i=0;i<perPage&&shown*perPage+i<total;++i){
            const PartyFriend& f=list[shown*perPage+i];char name[40];
            MenuSafe(f.name,name,sizeof(name),static_cast<unsigned>(shown*perPage+i+1));
            Set(rows[count++],name,f.playing?"Playing this game now. They get the invite in the Steam chat.":"Online in Steam. They get the invite in the Steam chat.");
        }
        Set(rows[count],pages>1?"More Friends":"Back",pages>1?"Shows the next friends. Back returns to the party.":"Return to the party.");
        ++count;
        const int choice=TitleDialog(task,"Invite a Friend",rows,count,static_cast<unsigned>(at));
        if(choice<0||closeRequested)break;
        if(static_cast<unsigned>(choice)+1==count){if(pages<2)break;shown=(shown+1)%pages;at=0;continue;}
        at=choice;
        sent=PartyInviteSend(list[shown*perPage+choice]);
    }
    titleSub=savedSub;
}
// ---- CO-OP CONFIG: the co-op settings (coop_settings.hpp) on one page, laid out as the game's own Config: the sections on
// the left, the chosen one's table on the right. Our own hand is on it (coop_page_rules.hpp), so its
// dialog's list reads no pad. Where the page can't be drawn: the plain dialogs, one per section. ----
// The beta's party has at most 3 players (the build-time switch, not a lowered cap).
#ifdef KH2COOP_BETA
constexpr int kDefaultPlayers=3;
#else
constexpr int kDefaultPlayers=2;
#endif
const char* const kSaveFailed="Could not save. The game folder may be write protected.";
const char* const kSavesHelp="Co-op has its own copy of your saves. This makes a new copy.";
void RewriteRows(const DialogRow* rows,unsigned count){for(unsigned i=0;i<count;++i){Text(LabelSlot(i),rows[i].label);HelpText(HelpSlot(i),rows[i].help);}}
void CopySavesAgain(void* task){
    DialogRow rows[2]{};
    Set(rows[0],"Keep My Co-op Saves","Go back. Nothing changes.");
    Set(rows[1],"Copy My Saves Again","Co-op starts over from your normal saves. The old co-op saves are kept in the game folder.");
    titleSub="Copy My Saves Again";
    if(TitleDialog(task,"Copy My Saves Again",rows,2,0)!=1||closeRequested)return;
    InfoPanelNotice(CoopFileCopyAgain()?L"Your saves were copied. Your old co-op saves were kept.":L"Your saves could not be copied. Nothing was changed.",8000);
}
constexpr int kConfigSections=4;
const CoopSection* ConfigSection(int at){return at==0?&CoopPartyRules():at==1?&CoopYourScreen():at==2?&CoopSystem():nullptr;}   // the last one: the saves
coop_page::Hand configHand;bool configFailed=false;
bool DrawConfig(){
    static const unsigned nobody[kPartyPlayerCount]{};
    lobby_page::Page page;page.tab="Co-op Config";page.cursor=configHand.section;page.line=std::string("Multimix ")+kModVersion;
    for(int i=0;i<kConfigSections;++i){const CoopSection* s=ConfigSection(i);page.buttons.push_back({s?s->name:"Co-op Saves"});}
    const CoopSection* s=ConfigSection(configHand.section);
    if(s)CoopShowSection(page,*s,configHand.line,configFailed?kSaveFailed:nullptr);
    else{
        page.settings={{"Your Normal Saves",{},0,"Stay as they are"},{"Your Co-op Saves",{},0,"Start over from them"},{"Old Co-op Saves",{},0,"Kept in the game folder"}};
        CoopAddLines(page.help,kSavesHelp);
    }
    if(!s)page.hints.push_back({"[Confirm]","Copy My Saves Again"});
    else if(CoopSectionUse(*s).use==coop_page::Use::kChange)page.hints.push_back({"[Confirm]","Change"});
    page.hints.push_back({"[Back]","Back"});
    return LobbyPageShow(page,nobody);
}
int ConfigTakes(coop_page::Button button){   // the page's dialog: -1 nothing, -2 Back, 0 the saves' question
    using coop_page::Does;
    coop_page::Section use[kConfigSections];
    for(int i=0;i<kConfigSections;++i){const CoopSection* s=ConfigSection(i);use[i]=s?CoopSectionUse(*s):coop_page::Section{coop_page::Use::kAct,0};}
    const coop_page::Step step=coop_page::Press(configHand,use,kConfigSections,button);
    if(step.does!=Does::kNothing)configFailed=false;
    if(step.does==Does::kStep)configFailed=!CoopSettingStep(ConfigSection(configHand.section)->rows[configHand.line],step.by);
    CoopPageAnswer("title",configHand,step);
    return step.does==Does::kClosed?-2:step.does==Does::kActed?0:-1;
}
// The plain dialogs: a section's settings as rows that change in place.
const CoopSection* plainSection=nullptr;
void SectionRows(const CoopSection& s,DialogRow* rows,int failedRow){
    for(int i=0;i<s.count;++i){
        const CoopSetting& x=s.rows[i];char line[96];
        std::snprintf(line,sizeof(line),"%s - %s",x.label,x.names[CoopSettingIndex(x)]);
        Set(rows[i],line,i==failedRow?kSaveFailed:CoopSettingHelp(x).c_str());
    }
}
bool CycleSetting(int row){
    if(!plainSection||row<0||row>=plainSection->count)return false;
    const CoopSetting& s=plainSection->rows[row];
    const bool failed=!CoopSettingStep(s,1)&&!CoopSettingFixed(s);
    DialogRow rows[kTitleRows]{};SectionRows(*plainSection,rows,failed?row:-1);
    RewriteRows(rows,static_cast<unsigned>(plainSection->count));
    return true;
}
void PlainConfig(void* task){
    int at=0;
    while(true){
        titleSub="Co-op Config";
        DialogRow rows[kTitleRows]{};
        for(int i=0;i<kConfigSections;++i){const CoopSection* s=ConfigSection(i);Set(rows[i],s?s->name:"Copy My Saves Again",s?s->help:kSavesHelp);}
        at=TitleDialog(task,"Co-op Config",rows,kConfigSections,static_cast<unsigned>(at));
        if(at<0||closeRequested)return;
        const CoopSection* s=ConfigSection(at);
        if(!s){CopySavesAgain(task);if(closeRequested)return;continue;}
        titleSub=s->name;plainSection=s;inPlaceRow=&CycleSetting;
        SectionRows(*s,rows,-1);
        TitleDialog(task,s->name,rows,static_cast<unsigned>(s->count),0);
        inPlaceRow=nullptr;plainSection=nullptr;
        if(closeRequested)return;
    }
}
void OnlineSettings(void* task){
    configHand={};configFailed=false;
    while(true){
        OpenPage(&DrawConfig,0);
        if(!pageUp){PlainConfig(task);break;}
        DialogRow row{};Set(row,"Co-op Config","");
        titleSub="Co-op Config";pageTakes=&ConfigTakes;
        const int choice=PageDialog(task,"Co-op Config",&row,1,0,[](int c){return c<0?kPageCloses:kPageStays;});
        pageTakes=nullptr;
        if(choice==kPageLost)continue;   // the plain one now
        if(choice<0||closeRequested)break;
        CopySavesAgain(task);
        if(closeRequested)break;
    }
    ClosePage(task);
}
// ---- The Online menu: with no role yet, the ONLINE button hosts or joins a party right here, over Steam (a private or
// a public lobby) or the network (Radmin VPN / LAN). Its pages look like the lobby: the choices as the LOAD page's files,
// and who would stand where on the right. The rows hold only letters, digits, dots, dashes and spaces. ----
void EndOnRole(){if(NetLinkHasRole())endRequested=true;}  // a page with no role: an accepted Steam invite joined meanwhile
bool SteamOffered(){return SteamPartyReady();}
lobby_page::Eyes EyesOf(unsigned look){return LookIs(look,"roxas")?lobby_page::kRoxasEyes:LookIs(look,"riku")?lobby_page::kRikuEyes:lobby_page::kSoraEyes;}
std::uint32_t PlaceColor(unsigned id){return NameTagsPlayerColor(id)|0x80000000u;}
// The places of a party of `size` that nobody has taken yet, after the ones who are on the page.
void FreePlaces(lobby_page::Page& page,unsigned size){
    for(unsigned id=static_cast<unsigned>(page.players.size());id<size&&id<kPartyPlayerCount;++id){
        page.numbers.push_back(static_cast<int>(id));page.players.push_back({"Open","",PlaceColor(id),false,false,true});}
}
// This player in the middle, with the free places of a party of `size` beside them.
char ownName[40]{};
void ReadOwnName(){   // as a page opens: it comes out of the settings files
    char real[40]{};if(!NameTagsOwnRealName(real,sizeof(real)))real[0]=0;
    MenuSafe(real,ownName,sizeof(ownName),1,"Player");
}
void OwnPlaces(lobby_page::Page& page,unsigned (&looks)[kPartyPlayerCount],unsigned size){
    looks[0]=CharacterSkinNextOwnLook();page.numbers.push_back(0);page.players.push_back({ownName,"",PlaceColor(0)});
    FreePlaces(page,size);
}
std::string OpenParties(int n){return n<1?"":std::to_string(n)+(n==1?" Party Open":" Parties Open");}
// The host's choices, kept in kh2coop_player.ini. The pause menu's Co-op page changes them too (coop_menu.cpp).
int hostPlayers=2;bool hostSteam=true,hostPublic=false,hostRead=false;char hostError[112]{};
void ReadHostChoices(){
    if(hostRead)return;hostRead=true;
    hostPlayers=SavedPlayerSettingInt("PLAYERS",SettingInt("KH2COOP_PLAYERS",kDefaultPlayers));if(hostPlayers<2||hostPlayers>static_cast<int>(kPartyPlayerCount))hostPlayers=kDefaultPlayers;
    hostPlayers=static_cast<int>(session_cap::ClampHostPlayers(static_cast<unsigned>(hostPlayers),SessionPlayerCap()));   // cut to this build's cap
    char value[16]{};
    hostSteam=!(SavedPlayerSetting("ONLINE_LINK",value,sizeof(value))&&!_stricmp(value,"network"));
    hostPublic=SavedPlayerSetting("ONLINE_LOBBY",value,sizeof(value))&&!_stricmp(value,"public");
}
void HostRows(DialogRow (&rows)[4]){
    ReadHostChoices();const bool steamOk=SteamOffered(),steam=hostSteam&&steamOk;char line[96];
    std::snprintf(line,sizeof(line),"Party Limit - %d",hostPlayers);
    Set(rows[0],line,BetaBuild()?"This beta takes 2 or 3 players. Press to change it.":"How many players your party takes. Press to change it.");
    if(steam)Set(rows[1],hostPublic?"Lobby - Public":"Lobby - Private",hostPublic?
        "Anyone can join while you play. They share your item bag. Press to change it.":
        "Only friends you invite and players with your code can join. Press to change it.");
    else Set(rows[1],"Lobby - Your Network","Players on your network or Radmin VPN see your party in their list.");
    if(!steamOk)Set(rows[2],"Connection - Network","Steam is not ready yet. Radmin VPN or your home network for now.");
    else Set(rows[2],steam?"Connection - Steam":"Connection - Network",steam?
        "Over Steam. Friends join with an invite or your code. Press to change it.":
        "Over Radmin VPN or your home network. Press to change it.");
    Set(rows[3],"Start the Party",hostError[0]?hostError:"Opens your party. Then friends can join and you pick a save for everyone.");
}
// Confirming one of the first three rows changes it in place (the dialog stays open).
bool CycleHost(int row){
    if(row<0||row>2)return false;
    ReadHostChoices();const bool steamOk=SteamOffered();
    if(row==0){hostPlayers=static_cast<int>(session_cap::NextPlayerCount(static_cast<unsigned>(hostPlayers),SessionPlayerCap()));SetPlayerSetting("PLAYERS",hostPlayers);}
    else if(row==1){if(hostSteam&&steamOk){hostPublic=!hostPublic;SetPlayerSettingText("ONLINE_LOBBY",hostPublic?"public":"private");}}
    else if(steamOk){hostSteam=!hostSteam;SetPlayerSettingText("ONLINE_LINK",hostSteam?"steam":"network");}
    hostError[0]=0;
    LogLine("native title config: host a party: %d players, %s, %s",hostPlayers,hostSteam&&steamOk?"Steam":"the network",hostPublic?"public":"private");
    DialogRow rows[4]{};HostRows(rows);RewriteRows(rows,4);
    return true;
}
bool StartHost(){
    ReadHostChoices();
    NetLinkStartParams p;p.host=true;p.players=hostPlayers;p.steam=hostSteam&&SteamOffered();p.publicLobby=hostPublic;
    p.listenPort=SettingInt("KH2COOP_LISTEN",27701);
    if(NetLinkStart(p)){hostError[0]=0;return true;}
    if(p.steam)std::snprintf(hostError,sizeof(hostError),"%s","Steam could not start the party. Is Steam running. Try again.");
    else std::snprintf(hostError,sizeof(hostError),"Network port %d is in use. Close the other game using it and try again.",p.listenPort);
    return false;
}
// The rows' "Lobby - Public" is a card's title and its second line; the pillars are the places the party will have.
bool DrawHost(){
    DialogRow rows[4]{};HostRows(rows);
    lobby_page::Page page;unsigned looks[kPartyPlayerCount]{};
    page.tab="Host a Party";page.cursor=pageCursor;
    page.line=!(hostSteam&&SteamOffered())?"On Your Network":hostPublic?"Public on Steam":"Private on Steam";
    for(const DialogRow& r:rows){
        const std::string label=r.label;const std::size_t dash=label.find(" - ");
        if(dash==std::string::npos)page.cards.push_back({label,"You Pick the Save",EyesOf(CharacterSkinNextOwnLook())});
        else page.cards.push_back({label.substr(0,dash),(page.cards.empty()?"Up to ":"")+label.substr(dash+3)});
    }
    OwnPlaces(page,looks,static_cast<unsigned>(hostPlayers));
    if(hostError[0])AddLines(page.notice,hostError);
    else AddLines(page.help,rows[std::clamp(pageCursor,0,3)].help);
    page.hints={{"[Confirm]",pageCursor==3?"Start":"Change"},{"[Back]","Back"}};
    return LobbyPageShow(page,looks);
}
bool HostPage(void* task){
    int at=0;hostError[0]=0;ReadOwnName();
    hostRead=false;   // read the saved choices again: Co-op Config's Party Size may have changed PLAYERS since
    while(true){
        OpenPage(&DrawHost,at);
        DialogRow rows[4]{};HostRows(rows);
        titleSub="Host a Party";inPlaceRow=&CycleHost;pageRefresh=&EndOnRole;
        const int choice=PageDialog(task,"Host a Party",rows,4,at,[](int){return kPageTurns;});
        inPlaceRow=nullptr;pageRefresh=nullptr;
        if(NetLinkHasRole())return true;
        if(choice==kPageLost)continue;
        if(choice<0||closeRequested)return false;
        at=choice;
        if(choice==3&&StartHost()){
            const bool steam=hostSteam&&SteamOffered();
            LogLine("native title config: hosting a party of %d over %s%s",hostPlayers,steam?"Steam":"the network",
                steam?(SteamPartyPublic()?" (public)":" (private)"):"");
            return true;
        }
    }
}
// ---- The parties a search finds, Steam's public ones or your network's: one page for the search, its long list and "nobody
// yet". Its own hand walks the list (its dialog has one row and reads no pad), so the list is as long as it has to be. ----
struct FoundParty{DialogRow row;char name[40];std::uint64_t id;bool dim;unsigned players,size;unsigned looks[kPartyPlayerCount];};
constexpr int kMostFound=50;   // as many as Steam is asked for
FoundParty found[kMostFound];int foundCount=0;
struct PartySearch{
    const char* name;const char* searching;const char* refused;
    bool(*fresh)();   // what an earlier search found still holds
    bool(*ask)();bool(*poll)();void(*stop)();void(*fill)();   // poll: true once it is over
    std::string(*nobody)();
    bool(*join)(int);
};
const PartySearch* search=nullptr;
int listAt=0;bool listAsking=false,listKnown=false;ULONGLONG listAskedAt=0;const char* listNotice=nullptr;
void Fill(FoundParty& f,std::uint64_t id,const char* name,bool beta,unsigned players,unsigned size,const char* looks,bool dim,const char* help){
    f=FoundParty{};char line[96],text[160];
    std::snprintf(f.name,sizeof(f.name),"%s",name);
    std::snprintf(line,sizeof(line),"%s%s - %u of %u",beta?"Beta - ":"",name,players,size);
    std::snprintf(text,sizeof(text),"%s%s",help,dim||beta==EditionIsBeta()?"":beta?" They have the beta.":" They have the full version.");Set(f.row,line,text);
    f.id=id;f.dim=dim;f.players=players;f.size=size;
    party_looks::Read(looks,f.looks);
    for(unsigned& look:f.looks)look=CharacterSkinShownLook(look);
}
void ListAsk(){listAskedAt=GetTickCount64();listAsking=search->ask();listNotice=listAsking?nullptr:search->refused;listKnown=listKnown||!listAsking;}
// A new search can bring the parties in another order: the hand stays on the one it was on.
void ListFill(){
    const std::uint64_t was=listAt<foundCount?found[listAt].id:0;const int at=listAt;
    search->fill();listKnown=true;listAt=std::clamp(at,0,std::max(0,foundCount-1));
    for(int i=0;i<foundCount;++i)if(was&&found[i].id==was)listAt=i;
    LogLine("native title config: the list of %d part%s",foundCount,foundCount==1?"y":"ies");
}
// On the pillars: who is in the party under the hand. They follow once the hand rests, so that a walk down the list doesn't
// build the characters of every party on the way.
bool DrawList(){
    static std::uint64_t last=0,shown=0;static ULONGLONG movedAt=0;const ULONGLONG now=GetTickCount64();
    lobby_page::Page page;unsigned looks[kPartyPlayerCount]{};char line[32];
    page.tab=search->name;page.cursor=listAt;page.line=listAsking?"Searching":OpenParties(foundCount);
    if(!foundCount){
        last=shown=0;
        page.list.push_back({listKnown?"No Open Party Yet":"Searching"});
        OwnPlaces(page,looks,std::min(3u,SessionPlayerCap()));
        if(!listNotice)AddLines(page.help,listKnown?search->nobody().c_str():search->searching);
        if(listKnown)page.hints.push_back({"[Confirm]","Search Again"});
    }else{
        for(int i=0;i<foundCount;++i){const FoundParty& f=found[i];
            std::snprintf(line,sizeof(line),"%u / %u",f.players,f.size);page.list.push_back({f.name,line,f.dim});}
        std::snprintf(line,sizeof(line),"%d / %d",listAt+1,foundCount);page.codeName="Party";page.code=line;
        const FoundParty& chosen=found[listAt];
        if(chosen.id!=last){last=chosen.id;movedAt=now;}
        const FoundParty* f=nullptr;
        for(int i=0;i<foundCount;++i)if(found[i].id==shown)f=&found[i];
        if(!f||now-movedAt>=180){f=&chosen;shown=chosen.id;}
        for(unsigned id=0;id<f->players&&id<kPartyPlayerCount;++id){
            looks[id]=f->looks[id];page.numbers.push_back(static_cast<int>(id));
            page.players.push_back({id?"Player "+std::to_string(id+1):std::string(f->name),id?"":"Host",PlaceColor(id),false,!id});}
        FreePlaces(page,f->size);
        if(!listNotice)AddLines(page.help,chosen.row.help);
        if(!chosen.dim)page.hints.push_back({"[Confirm]","Join"});
        page.hints.push_back({"[Triangle]","Search Again"});
    }
    if(listNotice)AddLines(page.notice,listNotice);
    page.hints.push_back({"[Back]","Back"});
    return LobbyPageShow(page,looks);
}
int ListTakes(coop_page::Button button){   // the page's dialog: -1 nothing, -2 Back, 0 the chosen party
    using coop_page::Button;
    constexpr int kMoved=1,kPicked=2,kBack=3,kCant=4;   // the game's menu sounds
    const auto sound=[](int id){Fn<std::uint32_t(__fastcall*)(int,char)>(0x2EB740)(id,1);};
    if(button==Button::kBack){sound(kBack);return -2;}
    if(button==Button::kConfirm){
        if(!foundCount){if(listKnown&&!listAsking){sound(kPicked);ListAsk();}return -1;}
        if(found[listAt].dim){sound(kCant);return -1;}   // the help says why
        sound(kPicked);return 0;
    }
    int to=listAt;
    if(button==Button::kUp||button==Button::kDown)to=coop_page::Wrapped(listAt+(button==Button::kUp?-1:1),foundCount);
    else if(foundCount&&(button==Button::kLeft||button==Button::kRight))   // a page of them at once
        to=std::clamp(listAt+(button==Button::kLeft?-lobby_page::kRowsShown:lobby_page::kRowsShown),0,foundCount-1);
    if(to==listAt)return -1;
    listAt=to;listNotice=nullptr;sound(kMoved);
    static const bool bench=SettingInt("KH2COOP_VPAD_LOG",0)==1;
    if(bench)LogLine("native title config: cursor %d",listAt);
    return -1;
}
void ListWatch(){
    constexpr ULONGLONG again=10000;   // nobody yet: it looks again by itself
    EndOnRole();
    const bool pressed=TitleButtonPressed();
    if(listAsking){if(search->poll()){listAsking=false;ListFill();}}
    else if(pressed||(!foundCount&&GetTickCount64()-listAskedAt>again))ListAsk();
}
// The same with the title's plain dialogs, for when the page can't be drawn: a search, then the parties seven at a time.
bool (*searchPoll)()=nullptr;
void SearchWatch(){EndOnRole();if(!endRequested&&searchPoll&&searchPoll())endRequested=true;}
bool Searching(void* task,const PartySearch& s){   // ends by itself when the search is over; false: Back
    DialogRow row{};Set(row,"Searching",s.searching);
    titleSub=s.name;searchPoll=s.poll;pageRefresh=&SearchWatch;inPlaceRow=[](int){return true;};
    const int choice=TitleDialog(task,s.name,&row,1,0);
    pageRefresh=nullptr;inPlaceRow=nullptr;searchPoll=nullptr;
    return choice==kDialogEnded&&!closeRequested;
}
bool NoneFound(void* task,const PartySearch& s,const char* help){  // true: search again
    DialogRow rows[2]{};Set(rows[0],"Search Again",help);Set(rows[1],"Back","Return to the Online menu.");
    titleSub=s.name;pageRefresh=&EndOnRole;
    const int choice=TitleDialog(task,s.name,rows,2,0);
    pageRefresh=nullptr;
    return choice==0&&!closeRequested&&!NetLinkHasRole();
}
int PlainFind(void* task,const PartySearch& s){   // the chosen party; -1: Back
    while(true){
        if(!s.ask()){NoneFound(task,s,s.refused);return -1;}
        const bool done=Searching(task,s);if(!done)s.stop();
        if(!done||NetLinkHasRole())return -1;
        s.fill();
        if(!foundCount){if(NoneFound(task,s,s.nobody().c_str()))continue;return -1;}
        for(int at=0;;){
            const int from=at/kListPerPage*kListPerPage,here=std::min(kListPerPage,foundCount-from);
            DialogRow rows[kListPerPage+1]{};for(int i=0;i<here;++i)rows[i]=found[from+i].row;
            const bool more=foundCount>kListPerPage;
            if(more)Set(rows[here],"More Parties","Shows the next parties. Back returns to the Online menu.");
            else Set(rows[here],"Search Again","Look for parties again.");
            titleSub=s.name;pageRefresh=&EndOnRole;
            const int choice=TitleDialog(task,s.name,rows,static_cast<unsigned>(here+1),static_cast<unsigned>(at-from));
            pageRefresh=nullptr;
            if(choice<0||closeRequested||NetLinkHasRole())return -1;
            if(choice==here){if(!more)break;at=from+kListPerPage<foundCount?from+kListPerPage:0;continue;}
            at=from+choice;
            if(!found[at].dim)return at;
        }
    }
}
bool FindParty(void* task,const PartySearch& s){   // true: we joined one, or an accepted Steam invite did
    search=&s;listAt=0;listAsking=false;listKnown=false;listNotice=nullptr;foundCount=0;
    if(s.fresh())ListFill();else ListAsk();
    while(true){
        OpenPage(&DrawList,0);
        int pick=-1;
        if(pageUp){
            DialogRow row{};Set(row,s.name,"");
            titleSub=s.name;pageTakes=&ListTakes;pageRefresh=&ListWatch;
            const int choice=PageDialog(task,s.name,&row,1,0,[](int){return kPageTurns;});
            pageTakes=nullptr;pageRefresh=nullptr;
            if(choice==kPageLost&&!NetLinkHasRole())continue;
            if(choice==0)pick=listAt;
        }else pick=PlainFind(task,s);
        if(NetLinkHasRole()||pick<0||closeRequested){s.stop();return NetLinkHasRole();}
        if(s.join(pick)){s.stop();return true;}
        listNotice="Could not join this party. Try again.";
    }
}
SteamParty foundSteam[kMostFound];int foundSteamCount=0;ULONGLONG steamAskedAt=0,foundSteamAt=0;   // found as of when Steam was asked: an answer can wait while another page is open
bool steamAsking=false;                    // a search is under way: the Online page's own, for its "3 Parties Open"
bool AskSteam(){if(steamAsking)return true;steamAskedAt=GetTickCount64();return steamAsking=SteamPartySearchParties();}
bool PollSteamParties(){const int n=SteamPartyPartiesResult(foundSteam,kMostFound);if(n<0)return false;foundSteamCount=n;foundSteamAt=steamAskedAt;steamAsking=false;return true;}
void FillFromSteam(){
    foundCount=foundSteamCount;
    for(int i=0;i<foundCount;++i){const SteamParty& p=foundSteam[i];char name[40];MenuSafe(p.name,name,sizeof(name),1,"Player");
        Fill(found[i],p.lobby,name,p.beta,p.players,p.size,p.looks,p.ours,p.ours?"A game on your own Steam account. Steam can not join it.":p.playing?"Join this party. They are playing already.":"Join this party. It waits at the title screen.");}
}
bool PublicParties(void* task){
    static const PartySearch steam{"Public Parties","Asking Steam for parties anyone can join.","Steam did not start the search. Try again in a moment.",
        []{return !steamAsking&&foundSteamCount&&GetTickCount64()-foundSteamAt<15000;},   // the Online page has just asked
        &AskSteam,&PollSteamParties,[]{},&FillFromSteam,
        []{
            char help[112]="Nobody has a public party open right now. This page keeps looking.";
            if(const int others=SteamPartyOtherVersions())std::snprintf(help,sizeof(help),"%d %s another version of the mod. Look for an update of yours.",others,others==1?"party runs":"parties run");
            return std::string(help);
        },
        [](int pick){
            NetLinkStartParams start;start.steam=true;start.lobby=foundSteam[pick].lobby;
            if(!NetLinkStart(start))return false;
            LogLine("native title config: joining a public party");return true;
        }};
    return FindParty(task,steam);
}
LanParty foundLan[kMostFound];int foundLanCount=0;
bool PollLan(){const int n=LanFindResult(foundLan,kMostFound);if(n<0)return false;foundLanCount=n;return true;}
void FillFromLan(){
    foundCount=foundLanCount;
    for(int i=0;i<foundCount;++i){const LanParty& p=foundLan[i];char name[40];
        if(p.name[0])MenuSafe(p.name,name,sizeof(name),1,"Player");
        else{char ip[32];std::snprintf(ip,sizeof(ip),"%s",p.address);if(char* c=std::strrchr(ip,':'))*c=0;std::snprintf(name,sizeof(name),"Party at %.30s",ip);}
        Fill(found[i],p.game,name,p.beta,p.players,p.size,p.looks,!p.sameBuild,p.sameBuild?"Join this party on your network.":SameVersionAdvice());}
}
bool NetworkParties(void* task){
    static const PartySearch network{"Your Network","Asking your network and Radmin VPN who hosts a party.","Could not look on the network. Try again in a moment.",
        []{return false;},&LanFindStart,&PollLan,&LanFindStop,&FillFromLan,
        []{return std::string("Nobody hosts a network party right now. With Radmin VPN, both PCs need it.");},
        [](int pick){
            const LanParty& p=foundLan[pick];
            NetLinkStartParams start;start.steam=false;std::snprintf(start.address,sizeof(start.address),"%s",p.address);
            start.listenPort=SettingInt("KH2COOP_LISTEN",27701);
            if(!NetLinkStart(start))return false;
            LogLine("native title config: joining the network party at %s",p.address);return true;
        }};
    return FindParty(task,network);
}
// Enter a Code: six slots; up and down change the letter, left and right move between the slots
// (a pad, or the arrow keys while the game is in front). The letters are the code's own: no 0 O 1 I L.
const char kCodeLetters[]="ABCDEFGHJKMNPQRSTUVWXYZ23456789";
int codeSlot[6]{-1,-1,-1,-1,-1,-1};unsigned codeAt=0;bool codeMissing=false;
void CodeRow(DialogRow& row){
    char line[96];int n=std::snprintf(line,sizeof(line),"Code ");
    for(unsigned i=0;i<6&&n>0&&n<static_cast<int>(sizeof(line));++i){const char c=codeSlot[i]<0?'-':kCodeLetters[codeSlot[i]];
        n+=std::snprintf(line+n,sizeof(line)-n,i==codeAt?" -%c-":" %c",c);}
    Set(row,line,codeMissing?"Six letters or digits are needed. Up and down change one. Left and right move.":
        "Up and down change the letter. Left and right move. Confirm joins the party.");
}
bool KeyDown(int key){
    if(!(GetAsyncKeyState(key)&0x8000))return false;
    DWORD pid=0;void* front=TrueForegroundWindow();if(front)GetWindowThreadProcessId(static_cast<HWND>(front),&pid);
    return pid==GetCurrentProcessId();
}
void CodeWatch(){
    EndOnRole();
    std::uint16_t pad=TitleRawPad();
    if(KeyDown(VK_UP))pad|=0x10;
    if(KeyDown(VK_RIGHT))pad|=0x20;
    if(KeyDown(VK_DOWN))pad|=0x40;
    if(KeyDown(VK_LEFT))pad|=0x80;
    static std::uint16_t held=0;static ULONGLONG heldSince=0,lastStep=0;
    const ULONGLONG now=GetTickCount64();const std::uint16_t dirs=static_cast<std::uint16_t>(pad&0xF0);
    std::uint16_t step=static_cast<std::uint16_t>(dirs&~held);   // a new press steps at once; held 0.4 s repeats every 0.11 s
    if(dirs!=held){held=dirs;heldSince=now;}
    else if(dirs&&now-heldSince>400&&now-lastStep>110)step=dirs;
    if(!step)return;
    lastStep=now;
    constexpr int letters=static_cast<int>(sizeof(kCodeLetters)-1);
    if(step&0x10)codeSlot[codeAt]=codeSlot[codeAt]<0?0:(codeSlot[codeAt]+1)%letters;
    else if(step&0x40)codeSlot[codeAt]=codeSlot[codeAt]<=0?letters-1:codeSlot[codeAt]-1;
    else if(step&0x20)codeAt=(codeAt+1)%6;
    else if(step&0x80)codeAt=(codeAt+5)%6;
    codeMissing=false;
    DialogRow row{};CodeRow(row);RewriteRows(&row,1);
}
bool CodeConfirm(int){
    for(int v:codeSlot)if(v<0){codeMissing=true;DialogRow row{};CodeRow(row);RewriteRows(&row,1);return true;}
    return false;   // complete: the dialog closes and the party is joined
}
bool EnterCode(void* task){
    codeAt=0;codeMissing=false;
    DialogRow row{};CodeRow(row);
    titleSub="Enter a Code";pageRefresh=&CodeWatch;inPlaceRow=&CodeConfirm;
    const int choice=TitleDialog(task,"Enter a Code",&row,1,0);
    pageRefresh=nullptr;inPlaceRow=nullptr;
    if(NetLinkHasRole())return true;
    if(choice!=0||closeRequested)return false;
    NetLinkStartParams p;p.steam=true;
    for(unsigned i=0;i<6;++i)p.code[i]=kCodeLetters[codeSlot[i]];
    if(!NetLinkStart(p))return false;
    LogLine("native title config: joining a party by its code");
    return true;
}
// No role: Rejoin Last Party (once there is one) / Host a Party / Enter a Code / Public Parties / Your Network; Back is the
// cancel button.
enum OnlineRow{kRejoin,kHost,kCode,kPublic,kNetwork,kOnlineRows};
OnlineRow onlineRows[kOnlineRows];unsigned onlineCount=0;   // the ones there are now
const char* onlineNotice=nullptr;   // what happened, instead of the first row's help until the hand moves
bool rejoinFailed=false;char rejoinHost[40]{};const char* rejoinWay="";
void ReadOnlineRows(){
    onlineCount=0;
    if(NetLinkRejoinAvailable()){   // first, so ONLINE and one press return to the party
        onlineRows[onlineCount++]=kRejoin;
        char name[40]{};rejoinWay=NetLinkRejoinOnSteam(name,sizeof(name))?"On Steam":"On Your Network";rejoinHost[0]=0;
        if(name[0])MenuSafe(name,rejoinHost,sizeof(rejoinHost),1,"Player");
    }
    for(const OnlineRow r:{kHost,kCode,kPublic,kNetwork})onlineRows[onlineCount++]=r;
}
bool NeedsSteam(OnlineRow r){return r==kCode||r==kPublic;}
void OnlineRowText(OnlineRow r,DialogRow& row){
    static constexpr const char* labels[kOnlineRows]{"Rejoin Last Party","Host a Party","Enter a Code","Public Parties","Your Network"};
    static constexpr const char* helps[kOnlineRows]{"Go back to the party you played in last.","Start a party. Friends join it from their own title screen.",
        "Type the six-character code a friend sees in their party. A Steam invite you accept joins by itself.",
        "Parties anyone can join. Pick one to join it.","Parties on your home network or on Radmin VPN."};
    Set(row,labels[r],NeedsSteam(r)&&!SteamOffered()?"Steam is not ready yet. Try again in a moment.":
        r==kRejoin&&rejoinFailed?"It could not start. Try again or ask for the party code.":helps[r]);
}
int onlineAt=0;
bool DrawOnline(){
    lobby_page::Page page;unsigned looks[kPartyPlayerCount]{};
    page.tab="Online";page.cursor=pageCursor;page.line=OpenParties(foundSteamCount);
    const unsigned own=CharacterSkinNextOwnLook();
    for(unsigned i=0;i<onlineCount;++i){
        const OnlineRow r=onlineRows[i];DialogRow row{};OnlineRowText(r,row);
        lobby_page::Card card{row.label,r==kRejoin?rejoinHost[0]?rejoinHost:rejoinWay:r==kHost?"Up to "+std::to_string(SessionPlayerCap())+" Players":
            r==kCode?"From a Friend":r==kPublic?"Join Someone New":"Home or Radmin VPN"};
        if(r==kRejoin){card.crown=rejoinHost[0]!=0;card.eyes=LookIs(own,"roxas")?lobby_page::kSoraEyes:lobby_page::kRoxasEyes;}
        if(r==kHost)card.eyes=EyesOf(own);
        card.dim=NeedsSteam(r)&&!SteamOffered();
        page.cards.push_back(card);
        if(static_cast<int>(i)==pageCursor&&!onlineNotice)AddLines(page.help,row.help);
    }
    if(onlineNotice)AddLines(page.notice,onlineNotice);
    OwnPlaces(page,looks,std::min(3u,SessionPlayerCap()));
    page.hints={{"[Back]","Back"}};
    return LobbyPageShow(page,looks);
}
void OnlineWatch(){
    constexpr ULONGLONG again=30000;   // the page's number of open parties stays true while it is open
    EndOnRole();
    if(pageCursor!=onlineAt)onlineNotice=nullptr;
    if(steamAsking)PollSteamParties();
    else if(pageUp&&SteamOffered()&&(!steamAskedAt||GetTickCount64()-steamAskedAt>again))AskSteam();
}
PageGoes OnlineGoes(int choice){return choice<0?kPageCloses:onlineRows[choice]==kCode||(NeedsSteam(onlineRows[choice])&&!SteamOffered())?kPageStays:kPageTurns;}   // the code is a dialog over the page
int OnlinePage(void* task){   // 1: a role started (the party lobby comes next), 0: back to the title
    int at=0;rejoinFailed=steamAsking=false;steamAskedAt=0;foundSteamCount=0;
    while(true){
        ReadOnlineRows();ReadOwnName();at=std::min(at,static_cast<int>(onlineCount)-1);onlineAt=at;
        OpenPage(&DrawOnline,at);
        DialogRow rows[kOnlineRows]{};for(unsigned i=0;i<onlineCount;++i)OnlineRowText(onlineRows[i],rows[i]);
        if(onlineNotice)std::snprintf(rows[at].help,sizeof(rows[at].help),"%s",onlineNotice);   // the plain dialog's
        titleSub="Online";pageRefresh=&OnlineWatch;
        LogLine("native title config: the Online menu, %s Rejoin Last Party%s",onlineRows[0]==kRejoin?"with":"no",pageUp?"":", the plain dialog");
        const int choice=PageDialog(task,"Online",rows,onlineCount,at,&OnlineGoes);
        pageRefresh=nullptr;if(choice!=kPageLost)onlineNotice=nullptr;
        if(NetLinkHasRole())return 1;
        if(choice==kPageLost)continue;
        if(choice<0||closeRequested)return 0;
        at=onlineAt=choice;hostError[0]=0;
        const OnlineRow r=onlineRows[choice];
        if(NeedsSteam(r)&&!SteamOffered())continue;
        const bool started=r==kRejoin?NetLinkRejoinLast():r==kHost?HostPage(task):r==kCode?EnterCode(task):r==kPublic?PublicParties(task):NetworkParties(task);
        if(started||NetLinkHasRole())return 1;
        if(closeRequested)return 0;
        rejoinFailed=r==kRejoin;
    }
}
// The host's party options: its limit, the lobby kind (on Steam) and leaving. True: the party was left.
int optionsLobbyRow=-1;
void LimitRow(DialogRow& row){
    char line[32];std::snprintf(line,sizeof(line),"Party Limit - %u",NetLinkPartyLimit());
    Set(row,line,NetLinkLowestLimit()==SessionPlayerCap()?"Every place the party can have is taken.":"How many players your party takes. Press to change it.");
}
bool CycleOptions(int row){
    if(row==0){
        const unsigned next=session_cap::NextPlayerCount(NetLinkPartyLimit(),SessionPlayerCap(),NetLinkLowestLimit());
        if(NetLinkSetPartyLimit(next)){hostPlayers=static_cast<int>(next);SetPlayerSetting("PLAYERS",hostPlayers);}
        DialogRow r{};LimitRow(r);Text(LabelSlot(0),r.label);HelpText(HelpSlot(0),r.help);return true;
    }
    if(row==optionsLobbyRow&&NetLinkIsSteam()){
        SteamPartySetPublic(!SteamPartyPublic());const bool on=SteamPartyPublic();   // it stays private when Steam can't hide our address
        SetPlayerSettingText("ONLINE_LOBBY",on?"public":"private");
        hostPublic=on;hostRead=true;
        DialogRow r{};Set(r,on?"Lobby - Public":"Lobby - Private",on?"Anyone can find your party in Public Parties. Press to make it private.":
            "Only invited friends and players with your code can join. Press to make it public.");
        Text(LabelSlot(static_cast<unsigned>(row)),r.label);HelpText(HelpSlot(static_cast<unsigned>(row)),r.help);return true;
    }
    return false;
}
void EndOffRole(){if(!NetLinkHasRole())endRequested=true;}
bool SureToLeave(void* task,const char* help){   // asked while somebody else is in the party
    DialogRow rows[2]{};Set(rows[0],"Stay in the Party","Go back. Nothing changes.");Set(rows[1],"Leave the Party",help);
    bool(*const inPlace)(int)=inPlaceRow;const char* const savedSub=titleSub;titleSub="Leave the Party";inPlaceRow=nullptr;pageRefresh=&EndOffRole;
    const int choice=TitleDialog(task,"Leave the Party",rows,2,0);
    titleSub=savedSub;inPlaceRow=inPlace;pageRefresh=nullptr;
    return choice==1&&!closeRequested;
}
// Remove a Player: who, then sure. The list is the party's at this moment; whoever left meanwhile is nobody else's place.
void RemoveAPlayer(void* task){
    bool(*const inPlace)(int)=inPlaceRow;const char* const savedSub=titleSub;
    struct Restore{bool(*row)(int);const char* sub;~Restore(){inPlaceRow=row;titleSub=sub;pageRefresh=nullptr;}}restore{inPlace,savedSub};
    inPlaceRow=nullptr;titleSub="Remove a Player";pageRefresh=&EndOffRole;
    DialogRow rows[kPartyPlayerCount]{};unsigned who[kPartyPlayerCount]{},count=0;char names[kPartyPlayerCount][32]{};
    for(unsigned id=1;id<kPartyPlayerCount;++id)if(NetLinkRemovableMask()&(1u<<id)){
        char safe[16],line[32];NameTagsPlayerName(id,names[count],sizeof(names[count]));MenuSafe(names[count],safe,sizeof(safe),id+1,"Player");
        std::snprintf(line,sizeof(line),"%uP  %s",id+1,safe);Set(rows[count],line,"Take this player out of your party.");who[count++]=id;}
    if(!count)return;
    const int pick=TitleDialog(task,"Remove a Player",rows,count,0);
    if(pick<0||closeRequested||!NetLinkHasRole())return;
    DialogRow sure[2]{};char line[48];std::snprintf(line,sizeof(line),"Remove %s",rows[pick].label);
    Set(sure[0],"Keep the Player","Go back. Nothing changes.");
    Set(sure[1],line,NetLinkIsSteam()?"They leave your party and can only come back if you pick them in Invite a Friend.":"They leave your party and cannot come back into it.");
    if(TitleDialog(task,"Remove a Player",sure,2,0)!=1||closeRequested)return;
    char now[32]{};NameTagsPlayerName(who[pick],now,sizeof(now));
    if((NetLinkRemovableMask()&(1u<<who[pick]))&&!std::strcmp(now,names[pick]))NetLinkRemovePlayer(who[pick]);
}
bool PartyOptions(void* task){
    const char* const savedSub=titleSub;
    struct Restore{const char* sub;~Restore(){titleSub=sub;inPlaceRow=nullptr;optionsLobbyRow=-1;}}restore{savedSub};
    int at=0;
    while(true){
        const bool steam=NetLinkIsSteam();
        DialogRow rows[4]{};unsigned count=0;
        optionsLobbyRow=-1;LimitRow(rows[count++]);
        if(steam){const bool on=SteamPartyPublic();optionsLobbyRow=static_cast<int>(count);Set(rows[count++],on?"Lobby - Public":"Lobby - Private",on?
            "Anyone can find your party in Public Parties. Press to make it private.":
            "Only invited friends and players with your code can join. Press to make it public.");}
        const int removeRow=NetLinkRemovableMask()?static_cast<int>(count):-1;
        if(removeRow>=0)Set(rows[count++],"Remove a Player","Take somebody out of your party.");
        const int leaveRow=static_cast<int>(count);
        Set(rows[count++],"Leave the Party","Close your party. The players who joined lose the connection.");
        const int backRow=static_cast<int>(count);
        if(count<4)Set(rows[count++],"Back","Return to your party.");   // the dialog has four rows
        titleSub="Party Options";inPlaceRow=&CycleOptions;
        const int choice=TitleDialog(task,"Party Options",rows,count,static_cast<unsigned>(at));
        inPlaceRow=nullptr;
        if(choice<0||closeRequested)return false;
        at=choice;
        if(choice==leaveRow){PartyView v;PartyGetView(v);if(!v.linked||SureToLeave(task,"Your party closes. The players who joined lose the connection.")){NetLinkLeave();return !NetLinkHasRole();}if(closeRequested)return false;}
        if(choice==removeRow){RemoveAPlayer(task);if(closeRequested)return false;if(!NetLinkRemovableMask())at=steam?3:2;continue;}   // nobody left: on Back, never on Leave the Party
        if(choice==backRow)return false;
    }
}
void RefreshLobbyTexts(){
    const std::uint32_t signature=PartyViewSignature();if(signature==lobbySignature)return;
    lobbySignature=signature;DialogRow rows[kLobbyRows]{};unsigned count=0;PartyLobbyRows(rows,count);
    for(unsigned i=0;i<count;++i){Text(LabelSlot(i),rows[i].label);HelpText(HelpSlot(i),rows[i].help);}
}
PageGoes LobbyGoes(int choice){
    if(choice<0)return kPageCloses;
    PartyView v;PartyGetView(v);
    if(v.leader)return choice==kLoad||choice==kNewGame?kPageCloses:kPageStays;
    return choice==kJoin&&JoinOpensList(v)?kPageCloses:kPageStays;
}
void PartyLobby(void* task){
    int at=-1;lobbyRefresh=&RefreshLobbyTexts;titleSub="Online";
    void(*then)()=nullptr;   // asked for once the page is gone: the save list reads the same menu files
    while(true){
        NetLinkTakeInviteStart();  // a role started from a Steam invite: this dialog shows its party already
        if(!NetLinkHasRole()){     // KH2 started on its own: host or join first
            lobbyRefresh=nullptr;
            const int started=OnlinePage(task);
            lobbyRefresh=&RefreshLobbyTexts;titleSub="Online";at=-1;
            NetLinkTakeInviteStart();
            if(!started||closeRequested)break;
            continue;
        }
        PartySaveNoteMemberLobby();
        PartyView v;PartyGetView(v);
        if(at<0)at=!v.leader?static_cast<int>(kJoin):v.steam&&!v.linked?static_cast<int>(kInvite):static_cast<int>(kLoad);
        OpenPage(&DrawLobby,at);
        DialogRow rows[kLobbyRows]{};unsigned count=0;PartyLobbyRows(rows,count);
        titleSub="Online";   // every page opened from here (Party Options, Invite a Friend) writes its own
        LogLine("native title config: the party's lobby (%s), cursor on row %d%s",v.leader?"host":"friend",at,pageUp?"":", the plain dialog");
        lobbySignature=PartyViewSignature();lobbyOpen=true;
        const int choice=PageDialog(task,"Online",rows,count,at,&LobbyGoes);
        lobbyOpen=false;
        if(!NetLinkHasRole()&&!closeRequested){LogLine("native title config: the host closed the party");onlineNotice=NetLinkWhyEnded();at=-1;continue;}
        if(choice==kPageLost)continue;
        if(choice<0&&!closeRequested)PartyLobbyBackedOut();  // Back: a member's waiting ask to join ends
        if(choice<0||closeRequested)break;       // Back, or the party asked for the title back
        PartyGetView(v);at=choice;
        if(v.leader){
            if(choice==kParty){if(PartyOptions(task))at=-1;if(closeRequested)break;}
            else if(choice==kCharacter){ChangeCharacter(task);if(closeRequested)break;}
            else if(choice==kInvite){if(v.steam)InviteFriends(task);else PartyInviteFriend();if(closeRequested)break;}
            else if(choice==kLoad){then=&PartyRequestList;break;}   // the title opens the save list; the party follows the pick
            else if(choice==kNewGame){then=&PartyRequestNewGame;break;} // the title starts NEW GAME; the party follows its screens
        }else{
            if(choice==kJoin){if(JoinOpensList(v)){then=&PartyRequestJoin;break;}PartyRequestJoin();}  // it asks again: stay here
            else if(choice==kMyCharacter){
                ChangeCharacter(task);
                if(closeRequested)break;
                if(!NetLinkHasRole()){onlineNotice=NetLinkWhyEnded();at=-1;}
            }
            else if(choice==kLeave){                                 // the Online menu next
                const bool sure=SureToLeave(task,"You leave this party. The others stay together.");
                if(closeRequested)break;
                if(!NetLinkHasRole()){onlineNotice=NetLinkWhyEnded();at=-1;}
                else if(sure){LobbyPageLeaves(false);NetLinkLeave();at=-1;}
            }
        }
    }
    ClosePage(task);
    if(then&&!closeRequested&&NetLinkHasRole())then();
    lobbyRefresh=nullptr;lobbyInfoMask=0;
}
bool NativeConfigTitleTask(void* task){
    if(configQueued&&!titleActive){
        configQueued=false;titleActive=true;closeRequested=false;
        std::uint8_t saved[44];std::memcpy(saved,reinterpret_cast<void*>(GameBase()+0x5B8700),44);
        const unsigned savedCamera=R<unsigned>(0xB1D810),savedVibration=R<unsigned>(0xB1D814);
        OnlineSettings(task);
        WriteTitleTable(saved);
        *reinterpret_cast<unsigned*>(GameBase()+0xB1D810)=savedCamera;
        *reinterpret_cast<unsigned*>(GameBase()+0xB1D814)=savedVibration;
        titleActive=false;closeRequested=false;titleSub="Co-op Config";inPlaceRow=nullptr;
        LogLine("native title config: the co-op settings closed");
        return true;
    }
    if(partyQueued&&!titleActive){
        partyQueued=false;titleActive=true;closeRequested=false;
        std::uint8_t saved[44];std::memcpy(saved,reinterpret_cast<void*>(GameBase()+0x5B8700),44);
        const unsigned savedCamera=R<unsigned>(0xB1D810),savedVibration=R<unsigned>(0xB1D814);
        PartyLobby(task);
        WriteTitleTable(saved);
        *reinterpret_cast<unsigned*>(GameBase()+0xB1D810)=savedCamera;
        *reinterpret_cast<unsigned*>(GameBase()+0xB1D814)=savedVibration;
        titleActive=false;closeRequested=false;titleSub="Co-op Config";inPlaceRow=nullptr;
        LogLine("native title config: the party lobby closed");
        return true;
    }
    return false;
}
bool NativeTitleDialogsReady(){return titleReady;}
// A one-off choice on the title (the NEW GAME's Play with the Party / Play Alone): the same list dialog as the co-op
// settings, the title's table and NEW GAME page values put back after it. The chosen row, -1 for Back or no dialog.
int NativeConfigTitleAsk(void* task,const char* heading,const char* const* rowLabels,const char* const* rowHelps,unsigned count,
                         unsigned initial){
    if(!titleReady||titleActive||count==0||count>4)return -1;
    DialogRow rows[4]{};for(unsigned i=0;i<count;++i)Set(rows[i],rowLabels[i],rowHelps[i]);
    std::uint8_t saved[44];std::memcpy(saved,reinterpret_cast<void*>(GameBase()+0x5B8700),44);
    const unsigned savedCamera=R<unsigned>(0xB1D810),savedVibration=R<unsigned>(0xB1D814);
    const char* const savedSub=titleSub;titleSub=heading;titleActive=true;closeRequested=false;
    const int choice=TitleDialog(task,heading,rows,count,initial);
    WriteTitleTable(saved);
    *reinterpret_cast<unsigned*>(GameBase()+0xB1D810)=savedCamera;
    *reinterpret_cast<unsigned*>(GameBase()+0xB1D814)=savedVibration;
    titleActive=false;closeRequested=false;titleSub=savedSub;
    return choice;
}
// Only one dialog at a time: a request while another is queued or open is dropped (no second dialog pops up later).
bool NativeConfigTitleBusy(){return partyQueued||configQueued||titleActive;}
void NativeConfigTitleParty(){if(!NativeConfigTitleBusy())partyQueued=true;}
void NativeConfigTitleSettings(){if(!NativeConfigTitleBusy())configQueued=true;}
bool NativeConfigTitleActive(){return titleActive;}
void NativeConfigTitleClose(){partyQueued=false;if(titleActive)closeRequested=true;}
} // namespace kh2coop

