#pragma once
// The install's own check, so that an install missing files does not fail silently. The installer ships kh2coop_files.txt
// in the mod folder (sha256, size and path of every file of the kit); at start the mod checks that each of its mod files is
// there at its listed size, logs the result and tells the player on screen when some are not. The list's hash is this PC's
// mod-data id: the games send it with their settings, and two games whose ids differ (an update on one PC only, a half
// copied mod) are told so.
// The OpenKH Mods Manager package ships the same files and the same list, plus a marker file kh2coop_package.txt (content:
// openkh): the advice in the notices then says Build, not "run Install.cmd again". The marker is not in the list, so it
// never changes the mod-data id: an installer player and an OpenKH player with the same release have the SAME id.

#include <cstddef>
#include <cstdint>

namespace kh2coop {

constexpr char kInstallFileList[] = "kh2coop_files.txt";  // in the mod folder (<mod_path>\kh2)
constexpr char kPackageMarker[] = "kh2coop_package.txt";  // in the mod folder: "openkh" in the Mods Manager package only

enum class InstallPackage { Installer, OpenKH };

struct InstallCheckResult {
    bool haveList = false;      // the mod folder has the installer's file list (a developer setup has none)
    unsigned listed = 0;        // mod files the list names
    unsigned missing = 0;       // of them, not there
    unsigned replaced = 0;      // of them, there with another size: another mod's, or half copied
    unsigned pictures = 0;      // of the replaced ones, HD pictures (remastered/): nothing co-op needs
    char firstBad[3][96] = {};  // the first few of both, as listed
    std::uint32_t dataId = 0;   // FNV-1a of the list's bytes (never 0 when there is a list); 0 = no list
    InstallPackage package = InstallPackage::Installer;  // what the marker file says (no file or anything else: the installer)
};

// The marker file in the mod folder: OpenKH when its text (spaces and line ends around it ignored) is exactly "openkh",
// the installer for no file, an empty one, a folder or anything else. Files only (tests call it).
InstallPackage InstallReadPackage(const char* assetRoot);
// The notices' texts (the information window's font has letters, digits, spaces and . - ! ? ' only), each into `out`.
const char* InstallMissingAdvice(InstallPackage package);  // "press Build in Mods Manager" / "run Install.cmd again"
void InstallMissingNotice(InstallPackage package, unsigned missing, char* out, std::size_t size);
void InstallReplacedNotice(InstallPackage package, unsigned replaced, char* out, std::size_t size);
void InstallDifferNotice(char* out, std::size_t size);

// Checks the mod folder `assetRoot` (<mod_path>\kh2) against its file list: files only, no game state (tests call it).
InstallCheckResult InstallCheckFolder(const char* assetRoot);

// A look's own files are in the mod folder: obj\<modelPrefix>.mdlx and .a.us (character_skin.cpp's rows need both), and
// for a dual-wield look its motion set obj\<modelPrefix>.mset. Files only (tests call it).
bool InstallLookFiles(const char* assetRoot, const char* modelPrefix, bool dual);

// What to do when two players' versions differ, for the menus and notices (menu font: letters, digits and . only).
const char* SameVersionAdvice();

void InstallCheckInit();          // OnInit, after CharacterSkinInit (the mod folder): the check, its log line
void InstallCheckFrame();         // every frame: a notice waiting for the field to be calm is shown
std::uint32_t InstallDataId();    // this PC's mod-data id (0 = no list: a developer setup, never compared)
// A player's settings arrived with their mod-data id: a different one (both PCs with a list) is logged and told once.
void InstallCheckPeerData(int playerId, std::uint32_t dataId);

}  // namespace kh2coop
