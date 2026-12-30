#pragma once
#include <iterator>
namespace kh2coop {
// body: 0 for a skin (another model on Sora's motions, modelPrefix), else the game object the character plays as;
// weapon: that one's own weapon object (copy_keyblade.cpp), 0 for a skin.
// owner: for a skin of another character (KH2COOP_SKIN_OF), the body character it is listed under at a save point
// (Riku's look on Sora's moves under Riku); null for Sora's own looks and for bodies.
// dual: a skin whose base rows also take its own motion set (<prefix>.mset), the game's dual-wield form (10, as Roxas's
// P_EX110_BTLF) and Roxas's dual-wield moveset (10); section: a save point section (KH2COOP_SECTION), never worn.
// voice: the game object whose battle voice the character's looks speak with (look_voice.cpp): a body's own object, a
// section's character's (Roxas: P_EX110, member 14), 0 for Sora's voice.
struct CharacterDefinition {const char* id;const char* label;const char* modelPrefix;unsigned body;unsigned weapon;const char* owner;bool dual;bool section;unsigned voice;};
inline constexpr CharacterDefinition kCharacters[]{
#define KH2COOP_CHARACTER(id,label,prefix) {id,label,prefix,0,0,nullptr,false,false,0},
#define KH2COOP_SKIN_OF(owner,id,label,prefix) {id,label,prefix,0,0,owner,false,false,0},
#define KH2COOP_DUAL_SKIN_OF(owner,id,label,prefix) {id,label,prefix,0,0,owner,true,false,0},
#define KH2COOP_BODY(id,label,object,weapon) {id,label,"",object,weapon,nullptr,false,false,object},
#define KH2COOP_SECTION(id,label,voice) {id,label,"",0,0,nullptr,false,true,voice},
#include "characters.inc"
#undef KH2COOP_CHARACTER
#undef KH2COOP_SKIN_OF
#undef KH2COOP_DUAL_SKIN_OF
#undef KH2COOP_BODY
#undef KH2COOP_SECTION
};
inline constexpr unsigned kCharacterCount=static_cast<unsigned>(std::size(kCharacters));
// Sora's own looks first (the local Config shows only those: its option rows hold four choices), then the skins of
// other characters, then the bodies.
constexpr unsigned CountLocal(){unsigned n=0;while(n<kCharacterCount&&!kCharacters[n].body&&!kCharacters[n].owner)++n;return n;}
constexpr unsigned CountSkins(){unsigned n=0;while(n<kCharacterCount&&!kCharacters[n].body&&!kCharacters[n].section)++n;return n;}
inline constexpr unsigned kLocalCharacterCount=CountLocal();
inline constexpr unsigned kSkinCount=CountSkins();  // every skin (kCharacters[1..kSkinCount-1] have model aliases)
// From kSkinCount on: the body characters and the sections (save point rows that only open their looks).
constexpr bool InOrder(){
 for(unsigned n=kLocalCharacterCount;n<kSkinCount;++n)if(!kCharacters[n].owner)return false;
 for(unsigned n=kSkinCount;n<kCharacterCount;++n)if((!kCharacters[n].body&&!kCharacters[n].section)||kCharacters[n].owner)return false;
 return true;
}
static_assert(InOrder(),"characters.inc: Sora's looks (KH2COOP_CHARACTER), then KH2COOP_SKIN_OF / KH2COOP_DUAL_SKIN_OF, then KH2COOP_BODY / KH2COOP_SECTION (character_skin.cpp's rows)");
static_assert(kLocalCharacterCount<=4,"Native option widgets currently support four character choices");
// A skin's owner: the body character or section it is listed under (kCharacterCount: none).
constexpr unsigned OwnerOf(unsigned look){
 if(look>=kCharacterCount||!kCharacters[look].owner)return kCharacterCount;
 for(unsigned c=kSkinCount;c<kCharacterCount;++c){
  const char* a=kCharacters[c].id;const char* b=kCharacters[look].owner;
  while(*a&&*a==*b){++a;++b;}
  if(!*a&&!*b)return c;
 }
 return kCharacterCount;
}
constexpr bool OwnersKnown(){for(unsigned n=kLocalCharacterCount;n<kSkinCount;++n)if(OwnerOf(n)==kCharacterCount)return false;return true;}
static_assert(OwnersKnown(),"characters.inc: a KH2COOP_SKIN_OF names a KH2COOP_BODY / KH2COOP_SECTION id that isn't there");
// The id of the character a look belongs to for its name and face: a skin's owner (its section's for Roxas), else its
// own. "roxas_section" counts as "roxas".
inline bool LookIs(unsigned look,const char* who){
 if(look>=kCharacterCount)return false;
 const char* id=kCharacters[look].owner?kCharacters[look].owner:kCharacters[look].id;
 auto same=[](const char* a,const char* b){while(*a&&*a==*b){++a;++b;}return *a==*b;};
 if(same(id,"roxas_section"))id="roxas";
 return same(id,who);
}
}
