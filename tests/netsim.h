// A narrow line on this computer: two real connections of FeliDesk joined through a relay
// that gives each direction a speed, a delay and a queue, as a home router does. Video is
// made of random bytes sized as an encoder would size them; nothing is captured or shown.
#pragma once
#include <cstddef>

namespace netsim {

struct Scenario {
    double mbps = 10;           // from the controlled computer to the viewer
    int delayMs = 20;           // one way
    size_t queueKb = 1024;      // what the line holds before it drops
    bool feedback = true;       // the viewer confirms frames; false: as an older viewer
    bool pingHints = true;      // slow pings are reported, as the host does
    size_t sendBufferKb = 0;    // SCTP send buffer, 0 for FeliDesk's own
    int maxMbps = 20;           // the most the encoder would use
    int fps = 60;
    int busySeconds = 10;       // how long the window is dragged, between two quiet spells
    double lossPercent = 0;     // packets lost at random on the way to the viewer
    int congestionModule = -1;  // SCTP's, -1 for FeliDesk's own
    int quietSeconds = 2;       // before the dragging; 0: the picture moves from the very start
    size_t keyKb = 0;           // size of a key frame; 0: from the rate
};

struct Result {
    bool connected = false;
    // while the window is dragged: from the picture being taken to its arrival
    double medianMs = 0, p95Ms = 0, worstMs = 0;
    double pingP95Ms = 0;
    double fps = 0, mbps = 0;
    double lateShare = 0;  // frames that took longer than 250 ms
    int keyRequests = 0;
    double firstPictureMs = -1;  // from the connection open to the first key frame whole at the viewer
    int keyFrames = 0;           // key frames sent in the whole run
};

Result run(const Scenario& scenario);

}  // namespace netsim
