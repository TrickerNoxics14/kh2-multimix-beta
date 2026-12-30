#pragma once
// A character's HUD face out of the game's own files: the picture (bar entry type 0x18) and its layout (0x19) named
// "face" in obj/<model>.a.us, as exe+0x3B57B0 finds them for the HUD (Sora P_EX100, Roxas P_EX110, Sora KH1
// P_EX100_KH1F, Riku P_EH000...). Each file is read once with the game's own read (exe+0x3F9850, which notes a BAR's
// place so its HD pictures are found) and kept for the session (50-700 KB each): a freed place could be taken for
// someone else's file. Its picture gets its texture the way a file load does. Used by the save menu's Character row
// (save_look.cpp) and the name bar (watch_bar.cpp). Game thread only.

#include <cstdint>

namespace kh2coop {

struct FaceFile {
    char path[48] {};
    std::uintptr_t picture = 0, layout = 0;           // IMGD and SEQD; 0: no face in it
    std::uint32_t pictureBytes = 0, layoutBytes = 0;
};

const FaceFile* FaceFromFile(const char* path);  // null: no such file, or no face in it (said once in the log)

// A picture on a texture the 2D draw finds at `block`: a number of its VRAM no other picture of the moment has (the HUD's
// frame is at 0x3600, its faces at 0x3D00-0x3F48). `texture` is 0x100 bytes on a 16-byte boundary, kept while it draws.
void PictureToTexture(void* texture, std::uintptr_t picture, int block);
void MakePicture(std::uintptr_t picture);  // once for an IMGD in memory of our own; FaceFromFile has done it for its files

}  // namespace kh2coop
