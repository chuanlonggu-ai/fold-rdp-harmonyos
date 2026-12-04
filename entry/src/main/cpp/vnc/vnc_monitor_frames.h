#pragma once

#include "vnc_monitor_region.h"

#include <mutex>

// Immutable snapshot for one selected screen.
struct VncScreenView {
    VncMonitorRegion region;
    int outputWidth = 0;
    int outputHeight = 0;
    bool visible = false;

    bool acceptsFrame(int width, int height) const {
        return visible && region.valid() && region.matches(width, height);
    }

    bool validOutput() const {
        if (outputWidth == 0 && outputHeight == 0) return true; // automatic
        return outputWidth >= 1 && outputHeight >= 1 &&
            outputWidth <= VncDesktop::kTextureEdge && outputHeight <= VncDesktop::kTextureEdge &&
            VncDesktop::accepts(outputWidth, outputHeight);
    }
};

// The UI reads or changes the selection independently of a potentially slow EGL swap.
// Only a receipt for the current selection can enable input for that screen.
class VncScreenPresentation {
public:
    struct Selection { VncScreenView view; uint64_t revision = 0; };

    Selection snapshot() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return selection_;
    }
    bool select(const VncScreenView& view, uint64_t& revision) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto& old = selection_.view;
        const bool changed = !(old.region == view.region) || old.visible != view.visible ||
            old.outputWidth != view.outputWidth || old.outputHeight != view.outputHeight;
        if (changed) {
            ++selection_.revision;
            selection_.view = view;
            presented_ = false;
        }
        revision = selection_.revision;
        return changed;
    }
    void invalidateReceipt() {
        std::lock_guard<std::mutex> lock(mutex_);
        ++selection_.revision;
        presented_ = false;
    }
    void rejectSelection(uint64_t revision) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (selection_.revision != revision) return;
        ++selection_.revision;
        selection_.view.visible = false;
        presented_ = false;
    }
    void record(uint64_t revision, bool presented) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (selection_.revision == revision) presented_ = presented;
    }
    bool ready(int width, int height) const {
        std::lock_guard<std::mutex> lock(mutex_);
        return presented_ && selection_.view.acceptsFrame(width, height);
    }
private:
    mutable std::mutex mutex_;
    Selection selection_{};
    bool presented_ = false;
};
