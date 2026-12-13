#include "vnc/vnc_frame_presenter.h"
#include "test_runner.h"
#include <chrono>

RDP_TEST_CASE(vnc_presenter_continues_while_display_stalls_and_preserves_all_damage) {
    std::mutex mutex;
    std::condition_variable cv;
    bool entered = false, release = false, correct = true;
    int calls = 0;
    uint64_t shown = 0;
    constexpr int width = 130, height = 9, stride = width*4+24;
    std::vector<uint8_t> desktop(stride * height, 0);
    VncFramePresenter presenter([&](const VideoFrame& frame, const VncFramePresenter::Ticket& t){
        std::unique_lock<std::mutex> lock(mutex);
        ++calls;
        if (t.number == 1) {
            entered = true;
            cv.notify_all();
            if (!cv.wait_for(lock, std::chrono::seconds(5), [&]{ return release; })) correct = false;
            for (size_t i = 0; i < frame.size; ++i) if (frame.data[i] != 0) correct = false;
        } else {
            for (int x = 0; x < width; ++x) {
                const auto expected = x >= 1 && x <= 96 ? x : 0;
                if (frame.data[2 * frame.stride + x*4] != expected) correct = false;
            }
            if (t.number == 97) {
                if (!frame.rawDamage || frame.dirtyX != 1 || frame.dirtyWidth != 96) correct = false;
            }
            if (t.number == 98 && frame.data[frame.stride+4] != 222) correct = false;
        }
        shown = t.number;
        cv.notify_all();
    });
    VideoFrame frame;
    frame.width = width; frame.height = height; frame.stride = stride;
    frame.size = desktop.size(); frame.data = desktop.data(); frame.vncConnectionSerial = 1;
    VncFramePresenter::Ticket t{};
    t.number = 1;
    RDP_ASSERT(presenter.submit(frame,t));
    {
        std::unique_lock<std::mutex> lock(mutex);
        RDP_ASSERT(cv.wait_for(lock, std::chrono::seconds(2), [&]{ return entered; }));
    }
    frame.dirtyY = 2; frame.dirtyWidth = frame.dirtyHeight = 1;
    for (int i = 1; i <= 96; ++i) {
        desktop[2*stride+i*4] = i;
        frame.dirtyX = i;
        ++t.number;
        RDP_ASSERT(presenter.submit(frame,t));
    }
    {
        std::unique_lock<std::mutex> lock(mutex);
        release = true;
        cv.notify_all();
        RDP_ASSERT(cv.wait_for(lock, std::chrono::seconds(2), [&]{ return shown == 97; }));
    }
    frame.dirtyX = frame.dirtyY = 1;
    desktop[stride+4] = 222;
    ++t.number;
    RDP_ASSERT(presenter.submit(frame,t));
    {
        std::unique_lock<std::mutex> lock(mutex);
        RDP_ASSERT(cv.wait_for(lock, std::chrono::seconds(2), [&]{ return shown == 98; }));
        RDP_ASSERT_EQ(calls,3);
        RDP_ASSERT(correct);
    }
    frame.vncConnectionSerial = 0;
    ++t.number;
    RDP_ASSERT(!presenter.submit(frame,t));
    presenter.stop();
    frame.vncConnectionSerial = 2;
    RDP_ASSERT(!presenter.submit(frame,t));
}

RDP_TEST_CASE(vnc_scaled_sparse_damage_matches_full_reference_on_both_grids) {
    constexpr int width = 131, height = 65, stride = width * 4 + 12;
    for (auto grid : {std::pair<int,int>{71,39}, {181,95}}) {
        std::vector<uint8_t> data(stride*height, 0);
        VideoFrame src, actual, expected;
        src.width = width; src.height = height; src.stride = stride;
        src.data = data.data(); src.size = data.size();
        VncTextureFrame scaled, reference;
        RDP_ASSERT(scaled.prepare(src, 1, actual, grid.first, grid.second));
        RawFrameDamage damage;
        damage.add({0,0,10,7});
        damage.add({width-10,height-7,10,7});
        for (auto r : damage) for (int y = r.y; y < r.y+r.h; ++y)
            std::memset(data.data()+y*stride+r.x*4, 185, r.w*4);
        src.rawDamage = &damage;
        src.dirtyX = src.dirtyY = 0; src.dirtyWidth = width; src.dirtyHeight = height;
        RDP_ASSERT(scaled.prepare(src, 1, actual, grid.first, grid.second));
        RDP_ASSERT(reference.prepare(src, 1, expected, grid.first, grid.second));
        RDP_ASSERT(actual.rawDamage && actual.rawDamage->size() == 2);
        int area = 0;
        for (auto r : *actual.rawDamage) area += r.area();
        RDP_ASSERT(area < grid.first*grid.second/10);
        RDP_ASSERT_EQ(std::memcmp(actual.data, expected.data, actual.size), 0);
    }
}

RDP_TEST_CASE(vnc_broad_updates_preserve_text_and_restore_identical_frames_after_surface_change) {
    const int w = 1031, h = 513, pitch = w*4+28;
    std::vector<uint8_t> src(pitch*h, 0), expected(w*h*4, 0);
    VideoFrame f;
    f.width = w; f.height = h; f.stride = pitch;
    f.data = src.data(); f.size = src.size(); f.vncConnectionSerial = 7;
    std::mutex mutex;
    std::condition_variable cv;
    int received = 0;
    bool ok = true;
    VncTextureFrame texture;
    VncFramePresenter pump([&](const VideoFrame& frame, const VncFramePresenter::Ticket& t) {
        std::lock_guard<std::mutex> lock(mutex);
        VideoFrame upload;
        ok &= texture.prepare(frame, t.number >= 4 ? 2 : 1, upload);
        ok &= std::memcmp(frame.data, expected.data(), expected.size()) == 0;
        if (t.number == 2) {
            int64_t area = 0;
            ok &= frame.rawDamage != nullptr;
            if (frame.rawDamage) for (auto r : *frame.rawDamage) area += r.area();
            ok &= area > 0 && area < w*h/8;
            for (auto xy : {std::pair<int,int>{65,21}, {w-12,h-9}}) {
                bool hit = false;
                if (frame.rawDamage) for (auto r : *frame.rawDamage) {
                    hit |= xy.first >= r.x && xy.first < r.x+r.w &&
                           xy.second >= r.y && xy.second < r.y+r.h;
                }
                ok &= hit;
            }
        }
        if (t.number == 3) ok &= upload.size == 0;
        if (t.number == 4) ok &= upload.size == expected.size() && upload.dirtyX < 0;
        ++received;
        cv.notify_all();
    });
    for (int i = 1; i <= 5; ++i) {
        if (i == 2) {
            for (auto xy : {std::pair<int,int>{65,21}, {w-12,h-9}}) {
                src[xy.second*pitch+xy.first*4] = 175;
                expected[(xy.second*w+xy.first)*4] = 175;
            }
        }
        if (i == 5) {
            for (int y = 0; y < h; ++y)
                std::memset(src.data()+size_t(y)*pitch, 73, w*4);
            std::fill(expected.begin(), expected.end(), 73);
        }
        if (i > 1) {
            f.dirtyX = f.dirtyY = 0;
            f.dirtyWidth = w; f.dirtyHeight = h;
        }
        VncFramePresenter::Ticket ticket{};
        ticket.number = i;
        RDP_ASSERT(pump.submit(f,ticket));
        std::unique_lock<std::mutex> lock(mutex);
        RDP_ASSERT(cv.wait_for(lock,std::chrono::seconds(3),[&]{return received==i;}));
    }
    pump.stop();
    RDP_ASSERT(ok);
}

RDP_TEST_CASE(vnc_coalesced_broad_redraw_restores_pixels_changed_then_reverted) {
    constexpr int width = 640, height = 320;
    std::vector<uint8_t> source(width * height * 4, 0);
    VideoFrame frame;
    frame.width = width;
    frame.height = height;
    frame.stride = width * 4;
    frame.data = source.data();
    frame.size = source.size();
    std::mutex mutex;
    std::condition_variable cv;
    bool drawing = false, release = false, finished = false, matches = false;
    VncFramePresenter presenter([&](const VideoFrame& current, const VncFramePresenter::Ticket& ticket) {
        std::unique_lock<std::mutex> guard(mutex);
        if (ticket.number == 1) {
            drawing = true;
            cv.notify_one();
            cv.wait_for(guard, std::chrono::seconds(4), [&]{ return release; });
            return;
        }
        matches = ticket.number == 4 && current.size == source.size() &&
            std::memcmp(current.data, source.data(), source.size()) == 0;
        finished = true;
        cv.notify_one();
    });
    VncFramePresenter::Ticket ticket{};
    ticket.number = 1;
    RDP_ASSERT(presenter.submit(frame, ticket));
    std::unique_lock<std::mutex> guard(mutex);
    RDP_ASSERT(cv.wait_for(guard, std::chrono::seconds(2), [&]{ return drawing; }));
    frame.dirtyX = frame.dirtyY = 0;
    frame.dirtyWidth = width;
    frame.dirtyHeight = height;
    const auto firstPixel = (40 * width + 20) * 4;
    const auto lastPixel = (270 * width + 580) * 4;
    source[firstPixel] = 255;
    ++ticket.number;
    RDP_ASSERT(presenter.submit(frame, ticket));
    source[firstPixel] = 0;
    source[lastPixel] = 127;
    ++ticket.number;
    RDP_ASSERT(presenter.submit(frame, ticket));
    ++ticket.number;
    RDP_ASSERT(presenter.submit(frame, ticket));
    release = true;
    cv.notify_one();
    RDP_ASSERT(cv.wait_for(guard, std::chrono::seconds(2), [&]{ return finished; }));
    RDP_ASSERT(matches);
}

RDP_TEST_CASE(vnc_dense_swaps_followed_by_sparse_edits_keep_the_last_full_image) {
    constexpr int w = 768, h = 256;
    std::vector<uint8_t> source(size_t(w)*h*4);
    std::mutex mutex;
    std::condition_variable wake;
    uint64_t shown = 0;
    bool correct = true;
    VncFramePresenter presenter([&](const VideoFrame& output, const VncFramePresenter::Ticket& t) {
        std::lock_guard<std::mutex> lock(mutex);
        correct &= output.size == source.size() &&
            std::memcmp(output.data, source.data(), source.size()) == 0;
        shown = t.number;
        wake.notify_one();
    });
    VideoFrame frame;
    frame.width = w;
    frame.height = h;
    frame.stride = w*4;
    frame.data = source.data();
    frame.size = source.size();
    for (unsigned i = 1; i <= 24; ++i) {
        VncFramePresenter::Ticket ticket{};
        ticket.number = i;
        const bool dense = i % 4 != 0;
        frame.dirtyX = dense ? 0 : w-1;
        frame.dirtyY = dense ? 0 : h-1;
        frame.dirtyWidth = dense ? w : 1;
        frame.dirtyHeight = dense ? h : 1;
        if (dense) std::fill(source.begin(), source.end(), static_cast<uint8_t>(i));
        else source.back() = 200;
        RDP_ASSERT(presenter.submit(frame, ticket));
        std::unique_lock<std::mutex> lock(mutex);
        RDP_ASSERT(wake.wait_for(lock, std::chrono::seconds(2), [&]{ return shown == i; }));
        RDP_ASSERT(correct);
    }
}

RDP_TEST_CASE(vnc_static_screen_retries_a_missing_surface_without_another_network_frame) {
    constexpr int size = 8;
    std::array<uint8_t, size*size*4> pixels{};
    pixels[3] = 127;
    std::mutex mutex;
    std::condition_variable wake;
    unsigned attempts = 0;
    bool correct = true;
    VncFramePresenter* active = nullptr;
    VncFramePresenter presenter([&](const VideoFrame& frame, const VncFramePresenter::Ticket& t) {
        std::lock_guard<std::mutex> lock(mutex);
        ++attempts;
        correct &= t.number == 1 && t.redraw == (attempts > 1) &&
            frame.dirtyX < 0 && frame.rawDamage == nullptr && frame.data[3] == 127;
        if (attempts < 3) active->requestRedraw(t.number);
        wake.notify_one();
    });
    active = &presenter;
    VideoFrame frame;
    frame.width = frame.height = size;
    frame.stride = size*4;
    frame.data = pixels.data();
    frame.size = pixels.size();
    VncFramePresenter::Ticket t{};
    t.number = 1;
    RDP_ASSERT(presenter.submit(frame, t));
    pixels.fill(0);
    std::unique_lock<std::mutex> lock(mutex);
    RDP_ASSERT(wake.wait_for(lock, std::chrono::seconds(2), [&]{return attempts == 3;}));
    presenter.requestRedraw(99);
    RDP_ASSERT(!wake.wait_for(lock, std::chrono::milliseconds(90), [&]{return attempts != 3;}));
    presenter.requestRedraw(); // New surface, still the same quiet desktop.
    RDP_ASSERT(wake.wait_for(lock, std::chrono::seconds(2), [&]{return attempts == 4;}));
    RDP_ASSERT(correct);
}

RDP_TEST_CASE(vnc_late_surface_retry_after_screen_replacement_only_exposes_current_pixels) {
    std::array<uint8_t, 16> oldScreen{}, newScreen{};
    newScreen.fill(204);
    std::mutex mutex;
    std::condition_variable wake;
    bool drawing = false, replaced = false, correct = true;
    unsigned currentCalls = 0;
    VncFramePresenter* active = nullptr;
    VncFramePresenter presenter([&](const VideoFrame& f, const VncFramePresenter::Ticket& t) {
        std::unique_lock<std::mutex> lock(mutex);
        if (t.number == 1) {
            correct &= !drawing;
            drawing = true;
            wake.notify_all();
            if (!wake.wait_for(lock, std::chrono::seconds(2), [&]{ return replaced; })) correct = false;
            active->requestRedraw(t.number); // The failed surface belongs to the retired screen.
        } else {
            correct &= t.number == 2 && f.vncConnectionSerial == 12 && t.selection.revision == 7 &&
                std::memcmp(f.data, newScreen.data(), newScreen.size()) == 0 &&
                t.redraw == (currentCalls != 0);
            ++currentCalls;
            wake.notify_all();
        }
    });
    active = &presenter;
    VideoFrame frame;
    frame.width = frame.height = 2;
    frame.stride = 8;
    frame.size = oldScreen.size();
    frame.data = oldScreen.data();
    frame.vncConnectionSerial = 11;
    VncFramePresenter::Ticket ticket{};
    ticket.number = 1;
    ticket.selection.revision = 6;
    RDP_ASSERT(presenter.submit(frame, ticket));
    std::unique_lock<std::mutex> lock(mutex);
    RDP_ASSERT(wake.wait_for(lock, std::chrono::seconds(2), [&]{ return drawing; }));
    ticket.number = 2;
    ticket.selection.revision = 7;
    frame.vncConnectionSerial = 12;
    frame.data = newScreen.data();
    RDP_ASSERT(presenter.submit(frame, ticket));
    replaced = true;
    wake.notify_all();
    RDP_ASSERT(wake.wait_for(lock, std::chrono::seconds(2), [&]{ return currentCalls == 1; }));
    presenter.requestRedraw();
    RDP_ASSERT(wake.wait_for(lock, std::chrono::seconds(2), [&]{ return currentCalls == 2; }));
    RDP_ASSERT(correct);
}
