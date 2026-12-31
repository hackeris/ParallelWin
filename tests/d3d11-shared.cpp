// Verify GPU writes and keyed mutex ownership between two D3D11 devices.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>

namespace {
template<class T> struct Com {
    T *ptr = nullptr;
    Com() = default;
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    void reset() { if (ptr) ptr->Release(); ptr = nullptr; }
    ~Com() { reset(); }
    T *operator->() const { return ptr; }
};

#define EXPECT(call, value) do { \
    HRESULT hr_ = call; \
    if (hr_ != static_cast<HRESULT>(value)) { \
        std::printf("line %d: %s returned %08lx, expected %08lx\n", __LINE__, #call, hr_, static_cast<HRESULT>(value)); \
        return false; \
    } \
} while (false)
#define OK(call) EXPECT(call, S_OK)

constexpr UINT width = 65, height = 19;
struct Side {
    Com<ID3D11Device> device;
    Com<ID3D11DeviceContext> context;
    Com<ID3D11Texture2D> image, staging;
    Com<ID3D11RenderTargetView> target;
    Com<IDXGIKeyedMutex> mutex;

    bool init(D3D_DRIVER_TYPE kind) {
        OK(D3D11CreateDevice(nullptr, kind, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                             &device.ptr, nullptr, &context.ptr));
        return true;
    }
    bool view() {
        OK(image->QueryInterface(IID_PPV_ARGS(&mutex.ptr)));
        OK(device->CreateRenderTargetView(image.ptr, nullptr, &target.ptr));
        D3D11_TEXTURE2D_DESC d{};
        image->GetDesc(&d);
        if (d.Width != width || d.Height != height || d.Format != DXGI_FORMAT_R8G8B8A8_UNORM) return false;
        d.BindFlags = d.MiscFlags = 0;
        d.Usage = D3D11_USAGE_STAGING;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        OK(device->CreateTexture2D(&d, nullptr, &staging.ptr));
        return true;
    }
    bool read(std::uint32_t expected, unsigned round) {
        context->CopyResource(staging.ptr, image.ptr);
        D3D11_MAPPED_SUBRESOURCE m{};
        OK(context->Map(staging.ptr, 0, D3D11_MAP_READ, 0, &m));
        unsigned errors = 0;
        for (unsigned y = 0; y < height; ++y) {
            const auto *p = reinterpret_cast<const std::uint32_t*>(static_cast<const BYTE*>(m.pData) + y * m.RowPitch);
            for (unsigned x = 0; x < width; ++x) {
                if (p[x] != expected && !errors++)
                    std::printf("round %u pixel %u,%u got %08x expected %08x\n", round, x, y, p[x], expected);
            }
        }
        context->Unmap(staging.ptr, 0);
        return !errors;
    }
};

struct Waiter {
    IDXGIKeyedMutex *mutex;
    HANDLE started;
    HRESULT result = E_FAIL;
    static DWORD WINAPI run(void *ptr) {
        auto& w = *static_cast<Waiter*>(ptr);
        SetEvent(w.started);
        w.result = w.mutex->AcquireSync(77, 5000);
        return 0;
    }
};

bool test(D3D_DRIVER_TYPE kind, bool nt) {
    Side a, b;
    if (!a.init(kind) || !b.init(kind)) return false;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
    if (nt) desc.MiscFlags |= D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
    OK(a.device->CreateTexture2D(&desc, nullptr, &a.image.ptr));
    {
        Com<IDXGIResource1> resource;
        OK(a.image->QueryInterface(IID_PPV_ARGS(&resource.ptr)));
        HANDLE handle = nullptr;
        if (nt) {
            Com<ID3D11Device1> dev;
            OK(b.device->QueryInterface(IID_PPV_ARGS(&dev.ptr)));
            OK(resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
                                            nullptr, &handle));
            const HRESULT hr = dev->OpenSharedResource1(handle, IID_PPV_ARGS(&b.image.ptr));
            CloseHandle(handle);
            OK(hr);
        } else {
            OK(resource->GetSharedHandle(&handle));
            OK(b.device->OpenSharedResource(handle, IID_PPV_ARGS(&b.image.ptr)));
        }
    }
    if (!a.view() || !b.view()) return false;
    std::uint32_t expected = 0;
    UINT64 key = 0;
    for (unsigned i = 0; i <= 32; ++i) {
        Side &s = (i & 1) ? b : a, &other = (i & 1) ? a : b;
        OK(s.mutex->AcquireSync(key, 1500));
        EXPECT(other.mutex->AcquireSync(key, 0), WAIT_TIMEOUT);
        if (i && !s.read(expected, i)) return false;
        if (i == 32) break;
        const unsigned red = (7 * i + 1) & 255, green = (19 * i + 33) & 255, blue = (91 - i) & 255;
        const float color[] = {red / 255.f, green / 255.f, blue / 255.f, 1.f};
        expected = 0xff000000u | (blue << 16) | (green << 8) | red;
        s.context->ClearRenderTargetView(s.target.ptr, color);
        key = 0x100000000ull + i;
        OK(s.mutex->ReleaseSync(key));
    }
    // The texture owner is destroyed while held. Wake any other device
    // waiting even for an unrelated key and keep the resource abandoned.
    Waiter waiter{b.mutex.ptr, CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    if (!waiter.started) return false;
    HANDLE thread = CreateThread(nullptr, 0, Waiter::run, &waiter, 0, nullptr);
    if (!thread) { CloseHandle(waiter.started); return false; }
    const DWORD started = WaitForSingleObject(waiter.started, 5000);
    a.target.reset();
    a.mutex.reset();
    a.image.reset();
    a.staging.reset();
    a.context.reset();
    a.device.reset();
    const DWORD done = WaitForSingleObject(thread, 6000);
    if (done != WAIT_OBJECT_0) ExitProcess(3);
    CloseHandle(thread);
    CloseHandle(waiter.started);
    if (started != WAIT_OBJECT_0) return false;
    EXPECT(waiter.result, WAIT_ABANDONED);
    EXPECT(b.mutex->AcquireSync(key, 0), WAIT_ABANDONED);
    EXPECT(b.mutex->AcquireSync(0, 0), WAIT_ABANDONED);
    std::printf("%s 32 handoffs, %u pixels, abandoned owner OK\n", nt ? "NT handle" : "legacy", 32 * width * height);
    return true;
}
}

int main(int argc, char **argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    const auto type = argc == 2 && !std::strcmp(argv[1], "warp") ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE;
    if (!test(type, false) || !test(type, true)) return 1;
    std::puts("D3D11_SHARED_OK");
    return 0;
}
