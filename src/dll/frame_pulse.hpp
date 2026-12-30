#pragma once
#include <cstdint>
namespace kh2coop {
// A frame pulse survives every collector invocation in that frame.
class FramePulse {
    std::uint16_t bits_=0;
    int frames_=0;
    std::uint64_t end_=0;
    bool started_=false;
public:
    void Set(std::uint16_t bits,int frames) { bits_=bits;frames_=frames;started_=false; }
    std::uint16_t Read(std::uint64_t frame) {
        if(frames_<=0) return 0;
        if(!started_) { end_=frame+static_cast<unsigned>(frames_);started_=true; }
        if(frame>=end_) { frames_=0;return 0; }
        return bits_;
    }
};
}
