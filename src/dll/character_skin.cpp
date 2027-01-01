// Isolated model aliases. Gameplay identity, animation names, stats and scripts
// remain those of the original player entry. No global Sora asset replacement.
// CHARACTER is a personal setting (kh2coop_player.ini, picked at a save point: save_look.cpp). The hooks go in whenever
// the skin files are there, and each game tells the others its look (avatar_link.cpp's features packet): the copy of the
// other player then wears it (form_look.cpp follows CharacterSkinObject). While nobody wears a skin the hooks hand every
// call to the game unchanged.
// A look that arrives waits for the next room's preload (AskFiles below): the copy built in a room must wear a look whose
// files that room loaded. Otherwise the game reads the model on the spot into a buffer of its size on the stack, a stack
// overflow.
// A body character (characters.inc KH2COOP_BODY; Riku) is no skin: his own model and motion set (Riku's P_EH000, his
// party member of The World That Never Was) on a player row of his own that takes the place of Sora's base body 0x54;
// Sora's forms and the worlds' own bodies stay Sora's. The row is Sora's (a player, type 0), not his: his own row is a
// party member's (type 1), and the game would run his party AI script on our player and fault in it (exe+0x1CC770 from
// P_EH000's script).
// Our look can also be picked at a save point (save_look.cpp, CharacterSkinSetOwnLook): worn from the next room's preload
// on, saved as CHARACTER, and sent to the other games at once.
#include "character_skin.hpp"
#include "character_catalog.hpp"
#include "avatar_link.hpp"
#include "bank_load_rules.hpp"
#include "heap_guard.hpp"
#include "offsets.hpp"
#include "preload_room_rules.hpp"
#include "install_check.hpp"
#include "common.hpp"
#include "party_link.hpp"
#include "session_cap_rules.hpp"
#include "copy_keyblade.hpp"
#include "map_ships.hpp"
#include "own_gear.hpp"
#include "eternal_session.hpp"
#include "party_players.hpp"
#include "puppet.hpp"
#include "follow.hpp"
#include <windows.h>
#include <intrin.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
namespace kh2coop {namespace {
// Alias object ids per skin (index character-1). Ids of 0x5000 and above crash the game right after the alias loads
// (a texture-sized allocation returns null). Real object ids stop at 0x1300 and the base ids of the Sora models at 0x961
// (each slot covers the bases below kBaseLimit), so the slots sit between, clear of both: packed from 0x1400 on, 0x980
// apart (the last ends at 0x4380), the body rows at 0x4400 and the World Map ships' row at 0x44A1 (map_ships.hpp).
constexpr unsigned kBaseLimit=0x980;
constexpr unsigned kSkinSlots=5;
constexpr unsigned kAliasStart[kSkinSlots]={0x1400,0x1D80,0x2700,0x3080,0x3A00};
static_assert(kSkinCount-1<=kSkinSlots,"characters.inc: more skins than alias slots (kAliasStart)");
constexpr unsigned AliasId(unsigned character,unsigned base){return kAliasStart[character-1]+base;}
constexpr unsigned kSoraBody=0x54;  // P_EX100: the base body a body character replaces
constexpr unsigned kBodyAlias=0x4400;  // + character: a body character's player row (no real object up there)
constexpr bool SlotsApart(){for(unsigned i=1;i<kSkinSlots;++i)if(kAliasStart[i]<kAliasStart[i-1]+kBaseLimit)return false;return true;}
static_assert(SlotsApart()&&kAliasStart[kSkinSlots-1]+kBaseLimit<=kBodyAlias&&kBodyAlias+kCharacterCount<kMapShipRow&&
              kMapShipRow<0x5000,"alias id ranges overlap (or reach 0x5000, which crashed)");
alignas(16) unsigned char rows[kSkinSlots][kBaseLimit][0x60]{};
bool present[kSkinSlots][kBaseLimit]{};
bool dualRow[kSkinSlots][kBaseLimit]{};  // a dual-wield skin's row (Row)
constexpr unsigned char kDualWieldForm=10;        // ObjectForm RoxasDualWield (P_EX110_BTLF's)
constexpr std::uint16_t kDualWieldMoveset=10;     // NeoMoveset of P_EX110_BTLF: Roxas's dual-wield moves
constexpr unsigned kRoxasMember=14;               // the skeleton table's Roxas entry (his hands' bones 172 / 63)
unsigned ownCharacter=0,peerCharacter=0;bool ready=false;
unsigned partyCharacters[kPartyPlayerCount]{};bool partyMode=false;
constexpr unsigned kPeerSlot=kPartyPlayerCount;  // peerFromNetwork's entry for the two-player peer
bool peerFromNetwork[kPartyPlayerCount+1]{};  // the look came from the other game (it wins over PEER_CHARACTER / CHARACTER_n)
// The other games' looks as they told us, put on at the next room preload (peerCharacter / partyCharacters are the
// ones the current room loaded).
unsigned pendingPeer=0,pendingParty[kPartyPlayerCount]{};bool pendingPeerSet=false,pendingPartySet[kPartyPlayerCount]{};
// Our own look picked at a save point (save_look.cpp): put on at the next room preload too, never mid-room (the game
// would build our body from files the room didn't load).
unsigned pendingOwn=0;bool pendingOwnSet=false;
void TakePending(){
 if(pendingOwnSet&&ownCharacter!=pendingOwn){
  LogLine("character skin: we wear %s from this room on (picked at a save point)",kCharacters[pendingOwn].id);
  const unsigned before=ownCharacter;
  ownCharacter=pendingOwn;
  OwnGearLookChanged(before,ownCharacter);  // each look its own gear (own_gear.cpp), before the room builds our Sora
 }
 pendingOwnSet=false;
 if(pendingPeerSet&&peerCharacter!=pendingPeer){
  LogLine("character skin: the other player's copy wears %s from this room on",kCharacters[pendingPeer].id);
  peerCharacter=pendingPeer;
 }
 pendingPeerSet=false;
 for(unsigned i=0;i<kPartyPlayerCount;++i){
  if(pendingPartySet[i]&&partyCharacters[i]!=pendingParty[i]){
   LogLine("character skin: player %u's copy wears %s from this room on",i+1,kCharacters[pendingParty[i]].id);
   partyCharacters[i]=pendingParty[i];
  }
  pendingPartySet[i]=false;
 }
}
char assetRoot[MAX_PATH]{};
using Lookup=std::uintptr_t(__fastcall*)(unsigned);
using Form=std::uint16_t(__fastcall*)(int);
using Ask=void(__fastcall*)(std::uint64_t,int,int,int);
Lookup realLookup=nullptr;Form realForm=nullptr;Ask realAsk=nullptr;
bool Alias(unsigned object,unsigned& character,unsigned& base){
 for(unsigned c=1;c<=kSkinSlots&&c<kSkinCount;++c)if(object>=kAliasStart[c-1]&&object<kAliasStart[c-1]+kBaseLimit){character=c;base=object-kAliasStart[c-1];return true;}
 return false;
}
unsigned Select(const char* env){char value[64]{};if(!SettingText(env,value,sizeof(value)))return 0;
 for(unsigned i=0;i<kCharacterCount;++i)if(!std::strcmp(value,kCharacters[i].id)){
  if(!session_cap::LookOffered(BetaBuild(),kCharacters[i].id)){  // the beta has no Riku and no dual-wield Roxas
   static unsigned char said[kCharacterCount];
   if(!said[i]){said[i]=1;LogLine("beta: %s is not in the beta, using sora",kCharacters[i].id);}
   return 0;
  }
  return i;
 }
 return 0;
}
// The dual-wield motion set the mod folder lacks (a half copied install): he plays Sora's moves with one Keyblade,
// logged once. install_check.cpp names missing files at start too.
void MissingOnce(const char* path){
 static char said[8][MAX_PATH];static unsigned count=0;
 for(unsigned i=0;i<count&&i<8;++i)if(!_stricmp(said[i],path))return;
 if(count<8)strcpy_s(said[count],path);
 ++count;
 LogLine("character skin: %s is missing from the mod folder: dual wield is off, Sora's moves (run Install.cmd again)",path);
}
// The effects file the game will ask for with a skin's model. It opens it without a test, so no file = no skin.
bool EffectsThere(const char* model){
 const char* extension=bank_load::EffectsExtension(reinterpret_cast<int(__fastcall*)()>(GameBase()+0x1501D0)());
 char path[MAX_PATH]{};std::snprintf(path,sizeof(path),"%s\\obj\\%s%s",assetRoot,model,extension);
 return GetFileAttributesA(path)!=INVALID_FILE_ATTRIBUTES;
}
std::uintptr_t Row(unsigned character,unsigned base){
 if(!character||character>=kSkinCount||character>kSkinSlots||base>=kBaseLimit)return 0;
 auto* row=rows[character-1][base];if(present[character-1][base])return reinterpret_cast<std::uintptr_t>(row);
 const auto original=realLookup(base);if(!original||*reinterpret_cast<const unsigned char*>(original+4)!=0)return 0;
 const char* name=reinterpret_cast<const char*>(original+8);
 if(std::strncmp(name,"P_EX100",7))return 0;
 char model[32]{};std::snprintf(model,sizeof(model),"%s%.24s",kCharacters[character].modelPrefix,name+7);
 char path[MAX_PATH]{};std::snprintf(path,sizeof(path),"%s\\obj\\%s.mdlx",assetRoot,model);
 const DWORD attributes=GetFileAttributesA(path);if(attributes==INVALID_FILE_ATTRIBUTES||(attributes&FILE_ATTRIBUTE_DIRECTORY))return 0;
 if(!EffectsThere(model))return 0;  // _LAST, _MEMO, _NPC and _WM have none: Sora's row (normal)
 // Collision with a real object is a hard refusal, never overwrite a game row.
 const unsigned alias=AliasId(character,base);if(realLookup(alias))return 0;
 std::memcpy(row,reinterpret_cast<const void*>(original),0x60);
 std::memset(row+8,0,32);std::memcpy(row+8,model,std::strlen(model));
 // A dual-wield skin (dual-wield Roxas): the rows on Sora's own motion set take the skin's (his own motions, carried onto
 // Sora's skeleton by tools/make_dual_roxas_rig.py), the game's dual-wield form (+0x57 = 10, as P_EX110_BTLF) and
 // Roxas's dual-wield moveset (+0x4E = 10).
 // The member (+0x4C) stays Sora's: his stats, abilities, Limits and voice. The forms and the worlds' special bodies
 // (their own motion sets) stay as the skin's other rows.
 bool dual=false;
 if(kCharacters[character].dual&&!std::strcmp(reinterpret_cast<const char*>(original+0x28),"P_EX100.mset")){
  char mset[32]{};std::snprintf(mset,sizeof(mset),"%s.mset",kCharacters[character].modelPrefix);
  std::snprintf(path,sizeof(path),"%s\\obj\\%s",assetRoot,mset);
  if(GetFileAttributesA(path)==INVALID_FILE_ATTRIBUTES)MissingOnce(path);
  else{
   std::memset(row+0x28,0,32);std::memcpy(row+0x28,mset,std::strlen(mset));
   row[0x57]=kDualWieldForm;*reinterpret_cast<std::uint16_t*>(row+0x4E)=kDualWieldMoveset;dual=true;
  }
 }
 present[character-1][base]=true;dualRow[character-1][base]=dual;
 LogLine("character skin: alias %#x for original %#x, %.32s -> %.32s%s; original gameplay id retained",alias,base,name,model,
     dual?" (dual wield: its own motions, form and moveset)":"");
 return reinterpret_cast<std::uintptr_t>(row);
}
// The weapon bones of an actor (exe+0x3D7620(actor, n) -> the skeleton table's (03system.bin "sklt", exe+0x3EAAE0)
// entry for its member exe+0x3B5C10, bone n): Sora's are his rig's 178 / 86. The dual-wield Roxas models are on Sora's rig
// (Roxas's 172 / 63 are Sora's 178 / 86 there), so Sora's own entry is right. An older mod folder has them on Roxas's rig
// and needs Roxas's entry (member 14: 172 / 63), so the hook is set only for such a model (DualModelBones).
using WeaponBone=int(__fastcall*)(std::uintptr_t,int);
WeaponBone realWeaponBone=nullptr;
bool DualRowAt(std::uintptr_t row){
 const auto begin=reinterpret_cast<std::uintptr_t>(rows),end=begin+sizeof(rows);
 if(row<begin||row>=end||(row-begin)%0x60)return false;
 const auto index=(row-begin)/0x60;return present[index/kBaseLimit][index%kBaseLimit]&&dualRow[index/kBaseLimit][index%kBaseLimit];
}
bool DualObject(unsigned object){
 unsigned character=0,base=0;
 return Alias(object&0xFFFFFFF,character,base)&&character<kCharacterCount&&kCharacters[character].dual;
}
// The bone count of the dual-wield look's base model in the mod folder (its BAR's model entry, type 4: u16 at
// +0x90+0x10); 0 when it can't be read.
unsigned DualModelBones(){
 for(unsigned c=1;c<kSkinCount;++c){
  if(!kCharacters[c].dual)continue;
  char path[MAX_PATH]{};std::snprintf(path,sizeof(path),"%s\\obj\\%s.mdlx",assetRoot,kCharacters[c].modelPrefix);
  std::FILE* f=nullptr;if(fopen_s(&f,path,"rb")!=0||!f)return 0;
  unsigned char head[16]{};unsigned bones=0;
  if(std::fread(head,1,16,f)==16&&!std::memcmp(head,"BAR\x01",4)){
   const unsigned count=*reinterpret_cast<const unsigned*>(head+4);
   for(unsigned i=0;i<count&&i<64&&!bones;++i){
    unsigned char e[16]{};if(std::fseek(f,16+16*static_cast<long>(i),SEEK_SET)||std::fread(e,1,16,f)!=16)break;
    if(*reinterpret_cast<const std::uint16_t*>(e)!=4)continue;
    const unsigned off=*reinterpret_cast<const unsigned*>(e+8);std::uint16_t n=0;
    if(!std::fseek(f,static_cast<long>(off)+0x90+0x10,SEEK_SET)&&std::fread(&n,2,1,f)==1)bones=n;
   }
  }
  std::fclose(f);return bones;
 }
 return 0;
}
int __fastcall HookWeaponBone(std::uintptr_t actor,int n){
 __try{
  if(actor&&n>=0&&n<2&&DualRowAt(*reinterpret_cast<const std::uintptr_t*>(actor+0x918))){
   const auto entry=reinterpret_cast<std::uintptr_t(__fastcall*)(int)>(GameBase()+0x3EAAE0)(kRoxasMember);
   if(entry)return *reinterpret_cast<const std::int16_t*>(entry+4+2*n);
  }
 }__except(EXCEPTION_EXECUTE_HANDLER){}
 return realWeaponBone(actor,n);
}
// Dual-wield Roxas with Magic and Drive: the player build (exe+0x3A7CB0 -> exe+0x405030) puts the row's form (+0x57,
// 10 for the dual wield) into the actor's form +0xDE0, the field a Drive Form sets (1 Valor .. 5 Final, 6 Anti); the root
// menu greys Drive for any form but 0 (exe+0x3F2EF5) and Magic and the Limits the same way. The second Keyblade and the
// moveset come with the build (the row), so after it the form goes back to 0 for these actors: they play as Sora in no
// form, with two Keyblades.
std::uintptr_t g_dualFormCleared[8]{};
void ClearDualForm(std::uintptr_t actor){
 if(!actor)return;
 __try{
  if(!DualRowAt(*reinterpret_cast<const std::uintptr_t*>(actor+0x918)))return;
  auto* form=reinterpret_cast<std::int32_t*>(actor+0xDE0);
  if(*form!=kDualWieldForm)return;
  *form=0;
  for(auto& a:g_dualFormCleared)if(a==actor)return;
  for(auto& a:g_dualFormCleared)if(!a){a=actor;LogLine("character skin: dual wield on %p: form 10 -> 0 after its build (Magic and Drive usable)",reinterpret_cast<void*>(actor));break;}
 }__except(EXCEPTION_EXECUTE_HANDLER){}
}
// The others' ships on the World Map (map_ships.cpp): WM_CURSOR's row as a WM_DUMMY (sub-type 3), model and motions kept.
std::uintptr_t ShipRow(){
 alignas(16) static unsigned char row[0x60]{};static int made=0;
 if(made)return made>0?reinterpret_cast<std::uintptr_t>(row):0;
 const auto original=realLookup(kMapShipObject);
 if(!original||realLookup(kMapShipRow)){made=-1;LogLine("map ships: no row for the others' ships (%s)",original?"the id is a real object's":"no WM_CURSOR row");return 0;}
 std::memcpy(row,reinterpret_cast<const void*>(original),0x60);
 *reinterpret_cast<unsigned*>(row)=kMapShipRow;row[5]=3;made=1;
 LogLine("map ships: row %#x = WM_CURSOR's (%.32s, type %#x) as a WM_DUMMY",kMapShipRow,reinterpret_cast<const char*>(row+8),row[4]);
 return reinterpret_cast<std::uintptr_t>(row);
}
// A body character's player row: Sora's base row with the character's model, motion set and weapon joint.
alignas(16) unsigned char bodyRows[kCharacterCount][0x60]{};
int bodyMade[kCharacterCount]{};  // 1 made, -1 refused
std::uintptr_t BodyRow(unsigned character){
 if(character>=kCharacterCount||!kCharacters[character].body)return 0;
 auto* row=bodyRows[character];
 if(bodyMade[character])return bodyMade[character]>0?reinterpret_cast<std::uintptr_t>(row):0;
 const auto sora=realLookup(kSoraBody),own=realLookup(kCharacters[character].body);
 if(!sora||!own||realLookup(kBodyAlias+character)){
  bodyMade[character]=-1;
  LogLine("character skin: no player row for %s (%s)",kCharacters[character].id,sora&&own?"the id is a real object's":"no row to start from");
  return 0;
 }
 std::memcpy(row,reinterpret_cast<const void*>(sora),0x60);
 *reinterpret_cast<unsigned*>(row)=kBodyAlias+character;
 row[7]=reinterpret_cast<const unsigned char*>(own)[7];
 std::memcpy(row+8,reinterpret_cast<const void*>(own+8),64);
 bodyMade[character]=1;
 LogLine("character skin: player row %#x for %s: Sora's, with %.32s / %.32s and weapon joint %u",kBodyAlias+character,
     kCharacters[character].id,reinterpret_cast<const char*>(row+8),reinterpret_cast<const char*>(row+0x28),row[7]);
 return reinterpret_cast<std::uintptr_t>(row);
}
std::uintptr_t __fastcall LookupRow(unsigned object){unsigned character=0,base=0;
 if(object==kMapShipRow)return ShipRow();
 if(object>kBodyAlias&&object<kBodyAlias+kCharacterCount)return BodyRow(object-kBodyAlias);
 if(Alias(object,character,base))return Row(character,base);
 return realLookup(object);
}
std::uint16_t __fastcall SelectForm(int form){const unsigned base=realForm(form);return static_cast<std::uint16_t>(CharacterSkinObject(base,false));}
bool AnySkin(){
 if(ownCharacter||peerCharacter||(pendingPeerSet&&pendingPeer)||(pendingOwnSet&&pendingOwn))return true;
 if(partyMode)for(unsigned i=0;i<kPartyPlayerCount;++i)if(partyCharacters[i]||(pendingPartySet[i]&&pendingParty[i]))return true;
 return false;
}
// This room's preload left the other players' bodies out, their Keyblades out (preload_room_rules.hpp).
bool othersLeftOut=false,bladesLeftOut=false;
// Decides that for a room's preload, before anything is swapped. One log line per change.
void RoomForOthers(unsigned base){
 othersLeftOut=bladesLeftOut=false;
 preload_room::Look looks[1+kPartyPlayerCount];unsigned count=0;
 const auto add=[&](unsigned body){looks[count++]={body,CharacterBodyRow(body)||DualObject(body)};};
 add(CharacterSkinObject(base,true));
 if(partyMode)for(unsigned player=0;player<kPartyPlayerCount;++player)add(CharacterSkinObjectForPlayer(base,player));
 const unsigned own=CharacterSkinObject(base,false);
 const bool ownNeedsPlain=CharacterBodyRow(own)||DualObject(own);
 const unsigned asked=preload_room::ExtraBodies(own,ownNeedsPlain,base,looks,count,false);
 const unsigned left=preload_room::ExtraBodies(own,ownNeedsPlain,base,looks,count,true);
 const unsigned players=NetLinkPartyLimit(),blades=players>1?players-1:0;
 const bool worn=*reinterpret_cast<const std::uint8_t*>(GameBase()+offsets::kForm)!=0;
 long long room=0;int blocks=0;
 const bool known=FileHeapRoom(room,blocks);
 const auto answer=preload_room::Decide(asked,left,blades,worn,known,room,FileHeapReserve());
 othersLeftOut=answer.bodiesOut;bladesLeftOut=answer.bladesOut;
 static int said=0;
 const int now=static_cast<int>(answer.why)*4+(answer.bodiesOut?2:0)+(answer.bladesOut?1:0);
 if(now!=said){
  said=now;
  LogLine("character skin: room preload: %s: the other players' bodies %s, their Keyblades %s (the file heap has %lld KB left)",
      answer.why==preload_room::Others::DriveWorn?"a Drive Form is worn":answer.why==preload_room::Others::NoRoom?"no room":"room again",
      answer.bodiesOut?"not asked for (plain until the next room)":answer.why!=preload_room::Others::Ask&&asked?"asked for (plain Sora would load as much)":"asked for",
      answer.bladesOut?"not asked for":"asked for",known?room>>10:-1LL);
 }
}
void __fastcall AskFiles(std::uint64_t object,int group,int flags,int options){
 const unsigned id=static_cast<unsigned>(object)&0xFFFFFFF;
 // The room's preload (group -1: the type's own; 5100 is a menu's model): the other players' Keyblades go with it.
 if(!AnySkin()){
  realAsk(object,group,flags,options);
  if(group<5000&&(id==0x236||id==realForm(0))){RoomForOthers(realForm(0));CopyKeybladePreload(realForm(0),flags,false,!bladesLeftOut);EternalSessionPreload();}
  return;
 }
 static unsigned logged=0;
 if(SettingInt("KH2COOP_CHARACTER_TRACE",0)&&logged++<100)LogLine("character skin: file request object %#llx group %d flags %d options %d",static_cast<unsigned long long>(object),group,flags,options);
 const unsigned base=realForm(0);
 // A body character's room asks for his body itself (our SelectForm gave it), not Sora's.
 if(id==0x236||((id==base||id==CharacterSkinObject(base,false))&&group<5000)){
  TakePending();  // the room's preload: the looks told since the last one are loaded now
  // Room for the others first: left out, their objects below are the plain one.
  if(group<5000)RoomForOthers(base);
  const unsigned own=CharacterSkinObject(base,false),peer=CharacterSkinObject(base,true);
  realAsk(own,group,flags,options);
  // A menu's model (group 5000 and up: the pause menu's own character, rebuilt after a Keyblade change) shows our own
  // look only: the other players' files there move files our Drive Form still uses, and the game then reads a moved motion
  // file and crashes (exe+0x3C859E, a motion entry named DUMM read as an object).
  const bool menuModel=group>=5000;
  if(peer!=own&&!menuModel)realAsk(peer,group,flags,options);
  bool anyBody=CharacterBodyRow(own)||(!menuModel&&CharacterBodyRow(peer)),baseAsked=own==base||(!menuModel&&peer==base);
  bool anyDual=DualObject(own)||(!menuModel&&DualObject(peer));
  if(partyMode&&!menuModel)for(unsigned player=0;player<kPartyPlayerCount;++player){
   const unsigned body=CharacterSkinObjectForPlayer(base,player);
   anyBody=anyBody||CharacterBodyRow(body);anyDual=anyDual||DualObject(body);
   if(body!=own&&body!=peer){realAsk(body,group,flags,options);baseAsked=baseAsked||body==base;}
  }
  // A body character plays Sora's moves on his own animations: body_motion.cpp reads Sora's motion set for them.
  // So does dual-wield Roxas: Sora's motion set fills the slots his own lacks (body_motion.cpp).
  if((anyBody||anyDual)&&!baseAsked)realAsk(base,group,flags,options);
  if(menuModel)LogLine("character skin: menu model own %#x in group %d (our own look only)",own,group);
  else LogLine("character skin: room preload own %#x peer %#x in group %d",own,peer,group);
  if(group<5000)CopyKeybladePreload(base,flags,anyBody,!bladesLeftOut);
  if(group<5000)EternalSessionPreload();
 }else realAsk(object,group,flags,options);
}
// A menu's model of an object: the layout model builder exe+0x2FEB20 (a vtable method) fills its slot with
// exe+0x3E63D0(slot, object, row or 0), the call that fills any actor's resource set (form_look.cpp's kSetFill). The
// Game Over screen builds the player's: the placeholder 0x236, which the game turns into the body it remembered
// (exe+0x2A24FA0, set by exe+0x3E0460), here Sora's own 0x54. With our skin the rooms load our alias's files instead of
// Sora's (AskFiles above), so P_EX100's model is nowhere and the game would fault on the file it doesn't find (address 4
// from exe+0x39CC89). Our Sora's body in such a menu is our alias: its files are in. Only that caller (return address
// exe+0x2FECFD): actors keep theirs.
using UiModel=void(__fastcall*)(void*,unsigned,std::uintptr_t);
UiModel realUiModel=nullptr;
bool remoteCard=false;  // the main page's card of another player is being built (CharacterSkinRemoteCard)
// The object's model file (obj/<name>.mdlx) is loaded in any group (exe+0x3DFEB0's entry +8 is the name).
constexpr int kDroppedGroup=10000;  // a dropped file's group is this much higher: still in memory, free for the next read
bool ModelLoaded(unsigned id,bool held=false){
 const auto entry=reinterpret_cast<std::uintptr_t(__fastcall*)(unsigned)>(GameBase()+0x3DFEB0)(id);
 if(!entry)return false;
 char name[48];std::snprintf(name,sizeof(name),"obj/%.32s.mdlx",reinterpret_cast<const char*>(entry+8));
 auto next=reinterpret_cast<std::uintptr_t(__fastcall*)(std::uint32_t)>(GameBase()+0x4AD270);
 std::uintptr_t r=*reinterpret_cast<const std::uintptr_t*>(GameBase()+0x29F33C8);
 for(int n=0;r&&n<8192;++n){
  if(*reinterpret_cast<const std::uint8_t*>(r+1)==3&&_stricmp(reinterpret_cast<const char*>(r+4),name)==0)
   return !held||*reinterpret_cast<const int*>(r+0x48)<kDroppedGroup;
  const std::uint32_t h=*reinterpret_cast<const std::uint32_t*>(r+0x70);
  r=h?next(h):0;
 }
 return false;
}
void __fastcall MenuModel(void* slot,unsigned object,std::uintptr_t row){
 // Another player's card (his look's object, not the 0x236 placeholder): his own look when its model is loaded; else
 // the placeholder (our own look, as before): building a model whose files aren't in faults (the Game Over note below).
 if(remoteCard&&reinterpret_cast<std::uintptr_t>(_ReturnAddress())==GameBase()+0x2FECFD){
  const unsigned id=object&0xFFFFFFF;
  if(id!=0x236){
   if(ModelLoaded(id)){realUiModel(slot,object,0);return;}
   object=0x236u|(object&0xF0000000u);
  }
 }
 if(ownCharacter&&reinterpret_cast<std::uintptr_t>(_ReturnAddress())==GameBase()+0x2FECFD){
  unsigned id=object&0xFFFFFFF;
  if(id==0x236){const unsigned body=*reinterpret_cast<const volatile unsigned*>(GameBase()+0x2A24FA0)&0xFFFFFFF;if(body)id=body;}
  const unsigned alias=CharacterSkinObject(id,false);
  if(alias!=id){
   static unsigned logged=0;
   if(logged++<10)LogLine("character skin: a menu builds the model of %#x (Sora's own body %#x): ours, %#x, instead (Sora's files aren't loaded with our skin)",object,id,alias);
   realUiModel(slot,alias|(object&0xF0000000u),0);return;
  }
 }
 realUiModel(slot,object,row);
}
}
// The object `character` shows for Sora's `base` object: a body character's own body for the base body, a skin's alias.
unsigned LookObject(unsigned character,unsigned base){
 if(character<kCharacterCount&&kCharacters[character].body)return base==kSoraBody&&BodyRow(character)?kBodyAlias+character:base;
 return Row(character,base)?AliasId(character,base):base;
}
std::uint32_t CharacterBaseObject(std::uint32_t object){unsigned character=0,base=0;
 if(Alias(object,character,base))return base;
 if(object>kBodyAlias&&object<kBodyAlias+kCharacterCount)return kSoraBody;
 return object;
}
std::uint32_t CharacterSkinObject(std::uint32_t object,bool peer){
 if(!ready)return object;
 const unsigned base=CharacterBaseObject(object),own=LookObject(ownCharacter,base);
 return peer?preload_room::Shown(LookObject(peerCharacter,base),own,base,othersLeftOut):own;
}
void CharacterSkinRemoteCard(bool on){remoteCard=on;}
std::uint32_t CharacterLookObject(unsigned character){return ready?LookObject(character,kSoraBody):kSoraBody;}
bool CharacterModelHeld(std::uint32_t object){return ModelLoaded(object,true);}
std::uint32_t CharacterSkinObjectForPlayer(std::uint32_t object,unsigned playerId){
 if(!partyMode||playerId>=kPartyPlayerCount)return CharacterSkinObject(object,true);
 if(!ready)return object;
 const unsigned base=CharacterBaseObject(object);
 return preload_room::Shown(LookObject(partyCharacters[playerId],base),LookObject(ownCharacter,base),base,othersLeftOut);
}
std::uint16_t CharacterBaseForm(int form){return realForm?realForm(form):reinterpret_cast<Form>(GameBase()+0x405190)(form);}
bool CharacterSkinEntry(std::uintptr_t row){
 const auto bodies=reinterpret_cast<std::uintptr_t>(bodyRows);
 if(row>=bodies&&row<bodies+sizeof(bodyRows)&&(row-bodies)%0x60==0)return bodyMade[(row-bodies)/0x60]>0;
 const auto begin=reinterpret_cast<std::uintptr_t>(rows),end=begin+sizeof(rows);
 if(row<begin||row>=end||(row-begin)%0x60)return false;
 const auto index=(row-begin)/0x60;return present[index/kBaseLimit][index%kBaseLimit];
}
bool CharacterBodyRow(std::uint32_t object){object&=0xFFFFFFF;return object>kBodyAlias&&object<kBodyAlias+kCharacterCount;}
std::uint32_t CharacterBodyWeapon(std::uint32_t object){return CharacterBodyRow(object)?kCharacters[(object&0xFFFFFFF)-kBodyAlias].weapon:0;}
namespace{
// A look's voice: a body character's own object, or its owner's voice for a skin on Sora's moves (Riku's body for his
// skin; the Roxas section's P_EX110 for Roxas's looks).
std::uint32_t VoiceOfLook(unsigned look){
 if(look>=kCharacterCount)return 0;
 if(kCharacters[look].voice)return kCharacters[look].voice;
 const unsigned owner=OwnerOf(look);
 return owner<kCharacterCount?kCharacters[owner].voice:0;
}
}
std::uint32_t CharacterVoiceObject(std::uint32_t object){
 object&=0xFFFFFFF;unsigned character=0,base=0;
 if(CharacterBodyRow(object))return VoiceOfLook(object-kBodyAlias);
 return Alias(object,character,base)?VoiceOfLook(character):0;
}
std::uint32_t CharacterOwnVoiceObject(){return ready?VoiceOfLook(CharacterSkinNextOwnLook()):0;}
// By the actor's row: a skin's actor keeps Sora's object id (its row is a copy of Sora's, id and all), so only the
// row (one of ours) tells its look.
std::uint32_t CharacterVoiceObjectOfRow(std::uintptr_t row){
 const auto bodies=reinterpret_cast<std::uintptr_t>(bodyRows);
 if(row>=bodies&&row<bodies+sizeof(bodyRows)&&(row-bodies)%0x60==0){
  const auto c=static_cast<unsigned>((row-bodies)/0x60);
  return bodyMade[c]>0?VoiceOfLook(c):0;
 }
 const auto begin=reinterpret_cast<std::uintptr_t>(rows);
 if(row<begin||row>=begin+sizeof(rows)||(row-begin)%0x60)return 0;
 const auto index=(row-begin)/0x60;
 if(!present[index/kBaseLimit][index%kBaseLimit])return 0;
 return VoiceOfLook(static_cast<unsigned>(index/kBaseLimit)+1);
}
unsigned CharacterSkinOwnLook(){return ready?ownCharacter:0;}
bool CharacterSkinReady(){return ready;}
unsigned CharacterSkinNextOwnLook(){return !ready?0:pendingOwnSet?pendingOwn:ownCharacter;}
// Somebody here wears a Riku look: us, the other player or a party member, the looks the next room puts on included.
// eternal_session.cpp loads Sora Riku's converted Session motions (2 MB, the Drive area) only then. In a party without a
// Riku look they would push the Olympus cup's top block past the heap's slack and zero our Wisdom motions
// (P_EX100_MAGF.mset), a crash at exe+0x3C8AF7 on the next attack.
bool CharacterSkinAnyRikuLook(){
 if(!ready)return false;
 const auto riku=[](unsigned look){return look!=0&&LookIs(look,"riku");};
 if(riku(ownCharacter)||(pendingOwnSet&&riku(pendingOwn)))return true;
 if(riku(peerCharacter)||(pendingPeerSet&&riku(pendingPeer)))return true;
 if(partyMode)
  for(unsigned i=0;i<kPartyPlayerCount;++i)
   if(riku(partyCharacters[i])||(pendingPartySet[i]&&riku(pendingParty[i])))return true;
 return false;
}
bool CharacterSkinSetOwnLook(unsigned look){
 if(!ready||look>=kCharacterCount||!CharacterSkinInstalled(look))return false;
 pendingOwn=look;pendingOwnSet=true;
 // Kept for the next launch, and for this one's own readers (KH2COOP_CHARACTER below).
 const bool saved=SetPlayerSettingText("CHARACTER",kCharacters[look].id);
 SetEnvironmentVariableA("KH2COOP_CHARACTER",kCharacters[look].id);
 LogLine("character skin: %s picked (from the next room on%s)",kCharacters[look].id,saved?"; saved as CHARACTER":"; kh2coop_player.ini not written");
 return true;
}
void CharacterSkinPartyOn(){
 if(partyMode)return;
 partyMode=true;  // the others' looks come by player id from now on
 LogLine("character skin: in a party: each player's look by player id");
}
// A role picked at the title (avatar_link.cpp NetLinkStart / NetLinkLeave). Off forgets the other players' looks (the next
// party tells theirs again).
void CharacterSkinSetParty(bool on){
 if(on){CharacterSkinPartyOn();return;}
 if(!partyMode)return;
 partyMode=false;
 for(unsigned i=0;i<kPartyPlayerCount;++i){partyCharacters[i]=0;pendingParty[i]=0;pendingPartySet[i]=false;peerFromNetwork[i]=false;}
 LogLine("character skin: no party now: the others' looks are forgotten");
}
const char* CharacterSkinAssetRoot(){return assetRoot;}
bool CharacterSkinInstalled(unsigned look){
 if(!look)return true;
 if(look<kCharacterCount&&!session_cap::LookOffered(BetaBuild(),kCharacters[look].id))return false;  // not in the beta
 if(look<kCharacterCount&&kCharacters[look].section)return false;  // a save point section, not a look
 if(look<kCharacterCount&&kCharacters[look].body)return true;  // the game's own files
 if(look>=kCharacterCount)return false;
 // Its .mdlx and .a.us, which Row needs: with the .mdlx alone the look would be offered and show Sora.
 return InstallLookFiles(assetRoot,kCharacters[look].modelPrefix,kCharacters[look].dual)&&EffectsThere(kCharacters[look].modelPrefix);
}
unsigned CharacterSkinShownLook(unsigned look){
 if(look>=kCharacterCount)look=0;
 if(!session_cap::LookOffered(EditionIsBeta(),kCharacters[look].id)){  // a full player's look: the beta's closest one
  const char* standIn=session_cap::StandInId(kCharacters[look].id);
  look=0;
  for(unsigned i=0;i<kCharacterCount;++i)if(!std::strcmp(standIn,kCharacters[i].id))look=i;
 }
 if(look&&!CharacterSkinInstalled(look))look=0;  // their skin isn't in our mod folder: they stay Sora here
 return look;
}
void CharacterSkinPeerLook(int playerId,unsigned look){
 if(!ready)return;
 look=CharacterSkinShownLook(look);
 if(partyMode&&playerId>=0&&playerId<static_cast<int>(kPartyPlayerCount)){
  const unsigned now=pendingPartySet[playerId]?pendingParty[playerId]:partyCharacters[playerId];
  if(now==look&&peerFromNetwork[playerId])return;
  if(now!=look)LogLine("character skin: player %d wears %s (from the next room on)",playerId+1,kCharacters[look].id);
  pendingParty[playerId]=look;pendingPartySet[playerId]=true;peerFromNetwork[playerId]=true;
  return;
 }
 const unsigned now=pendingPeerSet?pendingPeer:peerCharacter;
 if(now==look&&peerFromNetwork[kPeerSlot])return;
 if(now!=look)LogLine("character skin: the other player wears %s (their CO-OP CONFIG look; from the next room on)",kCharacters[look].id);
 pendingPeer=look;pendingPeerSet=true;peerFromNetwork[kPeerSlot]=true;
}
void CharacterSkinInit(){
 char dll[MAX_PATH]{};HMODULE module=nullptr;
 if(!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
    reinterpret_cast<LPCSTR>(&CharacterSkinInit),&module)||!GetModuleFileNameA(module,dll,MAX_PATH))return;
 char* slash=std::strrchr(dll,'\\');if(!slash)return;*slash=0;slash=std::strrchr(dll,'\\');if(!slash)return;*slash=0;
 strcpy_s(assetRoot,dll);
 ownCharacter=Select("KH2COOP_CHARACTER");peerCharacter=Select("KH2COOP_PEER_CHARACTER");
 partyMode=NetLinkPartyOnline();   // a host from the settings; a party from the title says so itself (CharacterSkinSetParty)
 if(partyMode)for(unsigned i=0;i<kPartyPlayerCount;++i){char name[32];std::snprintf(name,sizeof(name),"KH2COOP_CHARACTER_%u",i+1);partyCharacters[i]=Select(name);}
 if(ownCharacter&&!CharacterSkinInstalled(ownCharacter)){
  LogLine("character skin: %s's files are not in %s\\obj: you stay Sora",kCharacters[ownCharacter].id,assetRoot);
  ownCharacter=0;
 }
 bool anyInstalled=false;
 for(unsigned c=1;c<kSkinCount;++c)anyInstalled=anyInstalled||CharacterSkinInstalled(c);
 // No skin files: the hooks still go in (they hand every call on), for the room preload of the other players'
 // Keyblades (copy_keyblade.cpp).
 if(!anyInstalled&&!AnySkin())LogLine("character skin: no skin files in %s\\obj: looks off",assetRoot);
 const unsigned char lookup[]{0x48,0x89,0x5C,0x24,0x08,0x48,0x89,0x6C,0x24,0x10,0x48,0x89,0x74,0x24,0x18,0x57};
 const unsigned char form[]{0x48,0x89,0x5C,0x24,0x08,0x57,0x48,0x83,0xEC,0x20,0x48,0x63,0xD9,0xE8,0x9E,0xDC};
 const unsigned char ask[]{0x40,0x53,0x55,0x57,0x41,0x55,0x41,0x57,0x48,0x83,0xEC,0x30,0x45,0x8B,0xE9,0x41};
 const unsigned char menuModel[]{0x48,0x89,0x5C,0x24,0x08,0x48,0x89,0x74,0x24,0x10,0x57,0x48,0x83,0xEC,0x20,0x48};
 struct Guard{std::uintptr_t rva;const unsigned char* bytes;};const Guard guards[]{{0x3E0F10,lookup},{0x405190,form},{0x3E0660,ask},{0x3E63D0,menuModel}};
 for(const auto& g:guards)if(!kh2coop::ExeCodeIs(g.rva, g.bytes, 16)){LogLine("character skin: signature mismatch at %llX; disabled",static_cast<unsigned long long>(g.rva));return;}
 ready=InstallHookAlways(0x3E0F10,lookup,16,reinterpret_cast<void*>(LookupRow),reinterpret_cast<void**>(&realLookup),"character alias lookup")&&
  InstallHookAlways(0x405190,form,16,reinterpret_cast<void*>(SelectForm),reinterpret_cast<void**>(&realForm),"character body selection")&&
  InstallHookAlways(0x3E0660,ask,16,reinterpret_cast<void*>(AskFiles),reinterpret_cast<void**>(&realAsk),"character peer preload")&&
  InstallHookAlways(0x3E63D0,menuModel,16,reinterpret_cast<void*>(MenuModel),reinterpret_cast<void**>(&realUiModel),"character menu model (Game Over)");
 const unsigned char bone[]{0x40,0x53,0x48,0x83,0xEC,0x20,0x48,0x63,0xDA};
 const unsigned dualBones=ready?DualModelBones():0;
 if(dualBones==229)InstallHookAlways(0x3D7620,bone,sizeof(bone),reinterpret_cast<void*>(HookWeaponBone),reinterpret_cast<void**>(&realWeaponBone),"character dual-wield weapon bones (a dual model on Roxas's rig)");
 if(ready)LogLine("character skin: dual-wield model on %s (%u bones)%s",dualBones==228?"Sora's rig":dualBones==229?"Roxas's rig":"no known rig",dualBones,
     dualBones==228?": Sora's weapon bones, his casts, idle and scenes play on it":dualBones==229?": Roxas's weapon bones (run tools/make_dual_roxas_rig.py)":"");
 LogLine("character skin: %s, own %s / peer %s; model-only, next-launch setting",ready?"ready":"disabled",kCharacters[ownCharacter].id,kCharacters[peerCharacter].id);
}
// Dual-wield Roxas's second Keyblade: the game's player constructor builds weapon 1 only for a form value of 1-6 or
// 10, and only a room load hands it the row's 10 (above). A body built any other way (a Drive Form's Revert: form change
// exe+0x40CE60 to 0; a Game Over continue; Limit Form's or Anti's end) is the same dual row with form 0: weapon 1 stays
// empty until the next room load. Our own player on a dual row, out of any Drive Form, with weapon 0 and no weapon 1 for
// 0.8 s is given the weapon the constructor would have built (up to three tries, a second apart; a new body starts over).
// A body that had form 10 at its build is never touched: it has its weapon.
// KH2COOP_DUAL_SECOND_BLADE=0 turns only this step off; the whole feature also needs KH2COOP_DUAL_MAGIC=1 (same early-out
// as ClearDualForm).
// Gates: a room is loaded, the actor is our live field player, and the same actor was seen on two frames in a row.
std::uintptr_t g_dualBladeActor=0,g_dualBladeHad=0,g_dualBladeWeapon0=0,g_dualBladeSeen=0;ULONGLONG g_dualBladeNext=0;unsigned g_dualBladeTries=0;
void DualSecondBladeStep(std::uintptr_t actor){
 if(!actor){g_dualBladeActor=g_dualBladeHad=g_dualBladeSeen=0;return;}
 __try{
  const auto exe=GameBase();
  if(*reinterpret_cast<const std::uint8_t*>(exe+0x9BA8D0)==0||!ProxyIsFieldPlayer(actor)){g_dualBladeActor=g_dualBladeSeen=g_dualBladeHad=0;return;}  // loading, a scene, teardown
  if(WorldBehindMenu()){g_dualBladeActor=0;return;}  // nothing is built behind a menu; the 0.8 s restarts when it closes
  if(actor!=g_dualBladeSeen){g_dualBladeSeen=actor;g_dualBladeActor=g_dualBladeHad=0;return;}  // a new pointer must hold for a second frame
  const auto row=*reinterpret_cast<const std::uintptr_t*>(actor+0x918);
  const bool dual=DualRowAt(row);
  const bool drive=dual&&(*reinterpret_cast<const std::int32_t*>(actor+0xDE0)!=0||
   reinterpret_cast<char(__fastcall*)(std::uintptr_t)>(exe+0x3AA4F0)(actor)!=0);  // a Drive Form (1-6) or any form: a new body later is new
  if(!dual||drive){g_dualBladeActor=g_dualBladeHad=0;return;}
  // The same address with a new weapon 0 is a new body (a Game Over continue can rebuild in place).
  const auto weapon0=*reinterpret_cast<const std::uintptr_t*>(actor+0xD60);
  const auto weapon1=*reinterpret_cast<const std::uintptr_t*>(actor+0xD68);
  if(weapon0!=g_dualBladeWeapon0){g_dualBladeWeapon0=weapon0;g_dualBladeActor=g_dualBladeHad=0;}
  // A body that held its second Keyblade at any time had it taken off on purpose (a scene, a swap): left alone.
  if(weapon1!=0)g_dualBladeHad=actor;
  const ULONGLONG now=GetTickCount64();
  if(weapon0==0||weapon1!=0||actor==g_dualBladeHad){g_dualBladeActor=0;return;}
  // The build asks for no files and reads weapon 0's hidden bit once; the log line says what happened.
  if(actor!=g_dualBladeActor){g_dualBladeActor=actor;g_dualBladeNext=now+800;g_dualBladeTries=0;return;}
  if(now<g_dualBladeNext||g_dualBladeTries>=3)return;
  ++g_dualBladeTries;g_dualBladeNext=now+1000;
  CopyKeybladeGiveDualSecond(actor,row);
 }__except(EXCEPTION_EXECUTE_HANDLER){g_dualBladeActor=g_dualBladeSeen=0;}
}
void CharacterSkinDualFrame(){
 if(!ready)return;
 bool any=false;
 for(unsigned c=1;c<kSkinCount;++c)any=any||kCharacters[c].dual;
 if(!any||SettingInt("KH2COOP_DUAL_MAGIC",1)!=1)return;
 const auto exe=GameBase();
 ClearDualForm(*reinterpret_cast<const std::uintptr_t*>(exe+0x2A171C8));  // our player
 if(SettingInt("KH2COOP_DUAL_SECOND_BLADE",1)==1)DualSecondBladeStep(*reinterpret_cast<const std::uintptr_t*>(exe+0x2A171C8));
 for(unsigned i=0;i<2;++i)ClearDualForm(*reinterpret_cast<const std::uintptr_t*>(exe+0x2A239B0+8*i));  // party slots
 ClearDualForm(ProxyCloneActor());
 if(PartyPlayersEnabled())
  for(unsigned i=0;;++i){const int peer=PartyPlayersExtraPeer(i);if(peer<0)break;ClearDualForm(PartyPlayerForPeer(static_cast<unsigned>(peer)));}
}
bool CharacterDualActor(std::uintptr_t actor){
 if(!actor)return false;
 __try{return DualRowAt(*reinterpret_cast<const std::uintptr_t*>(actor+0x918));}__except(EXCEPTION_EXECUTE_HANDLER){return false;}
}
}
