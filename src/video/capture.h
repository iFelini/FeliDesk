// Screen capture: DXGI Desktop Duplication, with a GDI fallback for the cases where
// duplication is unavailable (some virtual displays, remote desktop sessions, old drivers).
#pragma once
#include <memory>
#include <utility>
#include <vector>

#include "video/d3d.h"

namespace fd::video {

enum class CaptureResult { NewImage, Unchanged, Lost };

class ScreenCapture {
public:
    virtual ~ScreenCapture() = default;
    // Waits up to timeoutMs for a new desktop image and copies it into texture().
    virtual CaptureResult acquire(unsigned timeoutMs) = 0;
    ID3D11Texture2D* texture() const { return texture_.Get(); }  // BGRA, unrotated
    const Device& device() const { return device_; }
    const MonitorInfo& monitor() const { return monitor_; }
    int rotation() const { return rotation_; }
    virtual const char* backend() const = 0;

    static std::unique_ptr<ScreenCapture> create(const MonitorInfo& monitor, bool forceGdi = false);

protected:
    Device device_;
    MonitorInfo monitor_;
    ComPtr<ID3D11Texture2D> texture_;
    int rotation_ = 0;
};

struct CursorState {
    bool visible = false;
    int x = 0, y = 0;  // hotspot position relative to the monitor
    uint64_t shapeSerial = 0;
    int width = 0, height = 0, hotX = 0, hotY = 0;
    Bytes pixels;  // BGRA, straight alpha
};

// The picture of a cursor: pixels, size and hot spot.
bool readCursor(HCURSOR cursor, CursorState& state);

// While FeliDesk dresses pointers of this computer in its own colours: the picture that is
// watched for each of those instead. An empty list ends it.
void setCursorStandIns(std::vector<std::pair<HCURSOR, CursorState>> standIns);

// Polls the system cursor. The shape is re-read only when the cursor handle changes.
class CursorWatcher {
public:
    // Returns true if position, visibility or shape changed.
    bool poll(const MonitorInfo& monitor, CursorState& state);

private:
    HCURSOR last_ = nullptr;
    uint64_t standIns_ = 0;  // which set of stand-ins the shape was read with
};

}  // namespace fd::video
