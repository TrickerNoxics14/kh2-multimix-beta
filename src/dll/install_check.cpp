#include "install_check.hpp"

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "chest_sync.hpp"
#include "common.hpp"
#include "character_skin.hpp"

namespace kh2coop {

namespace {

constexpr std::uint16_t kNoticeIcon = 41;   // an item whose icon the information window shows (avatar_link's notices)
constexpr int kPeerSlots = 8;               // player ids 0..5, and room to spare
InstallCheckResult g_result;
bool g_checked = false;
// Each notice waits for the field to be calm (ChestSyncShowText), in its own buffer: one that comes later (a friend's
// files differ, at the join) must not replace the other before it was shown. The one about our own files goes first.
char g_filesNotice[96] = "";
char g_differNotice[96] = "";
std::uint32_t g_peerData[kPeerSlots] = {};  // each player's last announced id (0 = none yet)

bool ReadWhole(const std::string& path, std::string& out) {
    std::FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "rb") != 0 || !f) return false;
    char chunk[16384];
    std::size_t n;
    while ((n = std::fread(chunk, 1, sizeof(chunk), f)) > 0) out.append(chunk, n);
    std::fclose(f);
    return true;
}

// Size of a file, or -1 when there is no such file (a folder counts as none).
long long FileSize(const std::string& path) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExA(path.c_str(), GetFileExInfoStandard, &data)) return -1;
    if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return -1;
    return (static_cast<long long>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
}

}  // namespace

InstallPackage InstallReadPackage(const char* assetRoot) {
    if (!assetRoot || !assetRoot[0]) return InstallPackage::Installer;
    const std::string path = std::string(assetRoot) + "\\" + kPackageMarker;
    if (FileSize(path) < 0 || FileSize(path) > 64) return InstallPackage::Installer;  // none, a folder, or far too long to be it
    std::string text;
    if (!ReadWhole(path, text)) return InstallPackage::Installer;
    const std::size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return InstallPackage::Installer;
    const std::size_t last = text.find_last_not_of(" \t\r\n");
    return text.compare(first, last - first + 1, "openkh") == 0 ? InstallPackage::OpenKH : InstallPackage::Installer;
}

const char* InstallMissingAdvice(InstallPackage package) {
    return package == InstallPackage::OpenKH ? "press Build in Mods Manager" : "run Install.cmd again";
}

void InstallMissingNotice(InstallPackage package, unsigned missing, char* out, std::size_t size) {
    // The information window's font has letters, digits, spaces and . - ! ? ' only.
    std::snprintf(out, size, "%u co-op file%s missing - %s", missing, missing == 1 ? " is" : "s are", InstallMissingAdvice(package));
}

void InstallReplacedNotice(InstallPackage package, unsigned replaced, char* out, std::size_t size) {
    // In Mods Manager the mod higher in the list wins, so Build alone never brings ours back.
    if (package == InstallPackage::OpenKH)
        std::snprintf(out, size, "Another mod replaced %u file%s - move Multimix to the top and press Build", replaced,
                      replaced == 1 ? "" : "s");
    else
        std::snprintf(out, size, "%u co-op file%s changed - %s", replaced, replaced == 1 ? " was" : "s were", InstallMissingAdvice(package));
}

void InstallDifferNotice(char* out, std::size_t size) {
    std::snprintf(out, size, "Co-op files differ from another player's - use the same mod version");
}

const char* SameVersionAdvice() {
    return g_result.package == InstallPackage::OpenKH ? "You need the same version. Get the newest zip and press Build."
                                                      : "You need the same version. Get the newest installer and run it.";
}

bool InstallLookFiles(const char* assetRoot, const char* modelPrefix, bool dual) {
    if (!assetRoot || !assetRoot[0] || !modelPrefix || !modelPrefix[0]) return false;
    const std::string base = std::string(assetRoot) + "\\obj\\" + modelPrefix;
    return FileSize(base + ".mdlx") >= 0 && FileSize(base + ".a.us") >= 0 && (!dual || FileSize(base + ".mset") >= 0);
}

InstallCheckResult InstallCheckFolder(const char* assetRoot) {
    InstallCheckResult r;
    if (!assetRoot || !assetRoot[0]) return r;
    const std::string root(assetRoot);
    std::string text;
    r.package = InstallReadPackage(assetRoot);  // the marker is not in the list: the id below never sees it. The public repo's install has only the marker
    if (!ReadWhole(root + "\\" + kInstallFileList, text)) return r;
    r.haveList = true;
    std::uint32_t h = 2166136261u;
    for (unsigned char c : text) h = (h ^ c) * 16777619u;
    r.dataId = h ? h : 1;
    // Lines: sha256 TAB size TAB path (under the kit's files/; the mod's own files start with mod/kh2/). '#' = a comment.
    constexpr char kPrefix[] = "mod/kh2/", kPictures[] = "remastered/";
    std::size_t pos = 0;
    while (pos < text.size()) {
        std::size_t end = text.find('\n', pos);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(pos, end - pos);
        pos = end + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        const std::size_t t1 = line.find('\t');
        const std::size_t t2 = t1 == std::string::npos ? std::string::npos : line.find('\t', t1 + 1);
        if (t2 == std::string::npos) continue;
        const std::string rel = line.substr(t2 + 1);
        if (rel.compare(0, sizeof(kPrefix) - 1, kPrefix) != 0) continue;  // the loader and the game-folder files: the installer's
        const long long want = std::strtoll(line.c_str() + t1 + 1, nullptr, 10);
        const std::string file = rel.substr(sizeof(kPrefix) - 1);
        std::string path = root + "\\" + file;
        for (char& c : path) if (c == '/') c = '\\';
        ++r.listed;
        const long long size = FileSize(path);
        if (size == want) continue;
        const unsigned bad = r.missing + r.replaced;
        if (bad < 3) std::snprintf(r.firstBad[bad], sizeof(r.firstBad[0]), "%s", file.c_str());
        if (size < 0) {
            ++r.missing;
        } else {
            ++r.replaced;
            if (file.compare(0, sizeof(kPictures) - 1, kPictures) == 0) ++r.pictures;
        }
    }
    return r;
}

void InstallCheckInit() {
    const char* root = CharacterSkinAssetRoot();
    g_result = InstallCheckFolder(root);
    g_checked = true;
    if (!g_result.haveList) {
        LogLine("install check: no %s in %s (not put there by the installer: nothing checked, no mod-data id)",
            kInstallFileList, root && root[0] ? root : "(no mod folder)");
        return;
    }
    const unsigned bad = g_result.missing + g_result.replaced;
    if (!bad) {
        LogLine("install check: all %u mod files there (%s package, mod-data id %08X)", g_result.listed,
            g_result.package == InstallPackage::OpenKH ? "OpenKH" : "installer", g_result.dataId);
        return;
    }
    // Pictures another mod puts over ours are the player's own choice. An installer has no other mods: they are damaged.
    const unsigned told = g_result.package == InstallPackage::OpenKH ? g_result.replaced - g_result.pictures : g_result.replaced;
    if (g_result.missing) InstallMissingNotice(g_result.package, g_result.missing, g_filesNotice, sizeof(g_filesNotice));
    else if (told) InstallReplacedNotice(g_result.package, told, g_filesNotice, sizeof(g_filesNotice));
    LogLine("install check: %u of %u mod files missing, %u of another size (%s%s%s%s%s%s): %s "
        "(%s package, mod-data id %08X)", g_result.missing, g_result.listed, g_result.replaced, g_result.firstBad[0],
        bad > 1 ? ", " : "", bad > 1 ? g_result.firstBad[1] : "",
        bad > 2 ? ", " : "", bad > 2 ? g_result.firstBad[2] : "", bad > 3 ? ", ..." : "",
        g_filesNotice[0] ? g_filesNotice : "only pictures, nothing to do",
        g_result.package == InstallPackage::OpenKH ? "OpenKH" : "installer", g_result.dataId);
}

void InstallCheckFrame() {
    char* notice = g_filesNotice[0] ? g_filesNotice : g_differNotice;
    if (!notice[0]) return;
    if (ChestSyncShowText(notice, kNoticeIcon)) {
        LogLine("notice: %s", notice);
        notice[0] = 0;
    }
}

std::uint32_t InstallDataId() { return g_checked ? g_result.dataId : 0; }

void InstallCheckPeerData(int playerId, std::uint32_t dataId) {
    const int slot = playerId >= 0 && playerId < kPeerSlots ? playerId : 0;
    if (dataId == g_peerData[slot]) return;
    g_peerData[slot] = dataId;
    const std::uint32_t ours = InstallDataId();
    if (!dataId || !ours) return;  // a developer setup on either side: nothing to compare
    if (dataId == ours) {
        LogLine("install check: P%d has the same mod files as us (mod-data id %08X)", playerId + 1, ours);
        return;
    }
    LogLine("install check: MOD FILES DIFFER: P%d has mod-data id %08X, we have %08X (an update on one PC only, "
        "or a half copied mod): both should use the same mod version (the same installer, or the same OpenKH package)",
        playerId + 1, dataId, ours);
    InstallDifferNotice(g_differNotice, sizeof(g_differNotice));
}

}  // namespace kh2coop
