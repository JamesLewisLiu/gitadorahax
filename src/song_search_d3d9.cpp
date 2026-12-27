#include "song_search_layer.hpp"
#include "log.hpp"

#include <d3d9.h>
#include <cstring>
#include <mutex>

namespace song_search {
namespace {
template <class T> struct Ref {
    T* ptr{};
    Ref() = default;
    Ref(const Ref&) = delete;
    Ref& operator=(const Ref&) = delete;
    ~Ref() { reset(); }
    void reset() { if (ptr) ptr->Release(); ptr = nullptr; }
};

struct Upload {
    std::shared_ptr<const Frame> uploaded;
    // System-memory staging is independent of the swap chain. Do not keep a
    // backbuffer reference across Present/Reset or alter any render state.
    Ref<IDirect3DSurface9> staging;
    IDirect3DDevice9* device_id{};
    D3DFORMAT format{};
    std::mutex lock;

    HRESULT draw(IDirect3DSurface9* target, D3DFORMAT type, const std::shared_ptr<const Frame>& frame) {
        Ref<IDirect3DDevice9> device;
        auto hr = target->GetDevice(&device.ptr);
        if (FAILED(hr) || !device.ptr) return E_FAIL;
        std::lock_guard guard(lock);
        if (!staging.ptr || device.ptr != device_id || type != format) {
            staging.reset();
            hr = device.ptr->CreateOffscreenPlainSurface(screen_width, bottom - top, type,
                D3DPOOL_SYSTEMMEM, &staging.ptr, nullptr);
            if (FAILED(hr) || !staging.ptr) return FAILED(hr) ? hr : E_FAIL;
            device_id = device.ptr;
            format = type;
            uploaded.reset();
        }
        if (uploaded != frame) {
            D3DLOCKED_RECT mapped{};
            hr = staging.ptr->LockRect(&mapped, nullptr, 0);
            if (FAILED(hr)) { staging.reset(); return hr; }
            constexpr int stride = screen_width * sizeof(std::uint32_t);
            if (mapped.Pitch == stride) {
                std::memcpy(mapped.pBits, frame->pixels.data(), stride * (bottom - top));
            } else {
                for (int y = 0; y < bottom - top; ++y)
                    std::memcpy(static_cast<char*>(mapped.pBits) + y * mapped.Pitch,
                                frame->pixels.data() + y * screen_width, stride);
            }
            hr = staging.ptr->UnlockRect();
            if (FAILED(hr)) { staging.reset(); return hr; }
            uploaded = frame;
        }
        const POINT origin{0, top};
        return device.ptr->UpdateSurface(staging.ptr, nullptr, target, &origin);
    }
};

// Publish the immutable pixels and the session's upload surface together.
// Snapshot under shared_lock, then perform all D3D calls outside that lock.
struct Layer {
    std::shared_ptr<const Frame> frame;
    std::shared_ptr<Upload> upload;
};
std::mutex shared_lock;
Layer current;

// gdxg.dll 420360 iterates a vector of 56-byte records. Spice may reorder
// adapters; identify SMALL by its actual surface, not a monitor number.
struct Chain { void* unused; IDirect3DSwapChain9* swap; std::uint8_t rest[40]; };
static_assert(sizeof(Chain) == 56 && offsetof(Chain, swap) == 8);
struct Chains { Chain* first; Chain* end; };

HRESULT present_layer(std::uint8_t* image, Layer& layer) {
    const auto count = *reinterpret_cast<const unsigned*>(image + 0x8f553c);
    auto* table = *reinterpret_cast<Chains**>(image + 0x8f9808);
    if (!table || count < 2 || count > 4 || !table->first ||
        uintptr_t(table->end) < uintptr_t(table->first) + sizeof(Chain) * count) return E_UNEXPECTED;
    // The game always presents MAIN first. Even a resized MAIN must never
    // receive search pixels. Check the usual SMALL slot first (index 3).
    for (unsigned i = count - 1; i > 0; --i) {
        auto* swap = table->first[i].swap;
        if (!swap) continue;
        Ref<IDirect3DSurface9> buffer;
        if (FAILED(swap->GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, &buffer.ptr)) || !buffer.ptr) continue;
        D3DSURFACE_DESC desc{};
        if (FAILED(buffer.ptr->GetDesc(&desc)) || desc.Width != screen_width || desc.Height != screen_height) continue;
        if ((desc.Format != D3DFMT_X8R8G8B8 && desc.Format != D3DFMT_A8R8G8B8) ||
            desc.MultiSampleType != D3DMULTISAMPLE_NONE) return D3DERR_NOTAVAILABLE;
        return layer.upload->draw(buffer.ptr, desc.Format, layer.frame);
    }
    return D3DERR_NOTFOUND;
}
} // namespace

void publish(std::shared_ptr<Frame> frame) {
    Layer next{std::move(frame), nullptr};
    std::lock_guard lock(shared_lock);
    if (next.frame) {
        const bool reuse = current.frame && current.frame->request == next.frame->request;
        next.upload = reuse ? current.upload : std::make_shared<Upload>();
    }
    std::swap(current, next); // Drop the old contents after unlocking.
}

void composite(std::uint8_t* image) noexcept {
    if (!visible()) return;
    Layer layer;
    try {
        { std::lock_guard lock(shared_lock); layer = current; }
        if (!layer.frame || layer.frame->request->choice != Request::waiting) return;
        auto& request = *layer.frame->request;
        const auto hr = present_layer(image, layer);
        if (FAILED(hr)) {
            request.choice = Request::cancelled;
            log_warning("SEARCH: SMALL backbuffer unavailable ({:#x}); closing layer", unsigned(hr));
        } else {
            request.last_frame = GetTickCount64();
            if (!request.presented.exchange(true)) log_info("SEARCH: layer drawn on 800x1280 Subscreen");
        }
    } catch (...) {
        if (layer.frame) layer.frame->request->choice = Request::cancelled;
    }
}
} // namespace song_search
