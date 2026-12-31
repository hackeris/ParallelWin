// Integration test for Microsoft's MiniEngine CommandListManager and
// CommandAllocatorPool. All scheduling and allocator reuse goes through
// the upstream classes. Only the small data-transform workload is local.
#include "pch.h"
#include "CommandListManager.h"
#include "mini-shader.h"
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;
namespace Graphics {
CommandListManager g_CommandManager;
}

// MiniEngine's command queues expose Execute and Discard to CommandContext.
// This test supplies the command recording side of that interface.
class CommandContext {
    CommandQueue &queue;
    ID3D12CommandAllocator *allocator = nullptr;
    ComPtr<ID3D12GraphicsCommandList> list;

  public:
    CommandContext(D3D12_COMMAND_LIST_TYPE type, ID3D12CommandAllocator *&previous, unsigned &hits)
        : queue(Graphics::g_CommandManager.GetQueue(type)) {
        Graphics::g_CommandManager.CreateNewCommandList(type, list.GetAddressOf(), &allocator);
        ASSERT(list && allocator && list->GetType() == type);
        if (previous == allocator)
            ++hits;
        previous = allocator;
    }
    ID3D12GraphicsCommandList *operator->() const { return list.Get(); }
    uint64_t execute() {
        auto value = queue.ExecuteCommandList(list.Get());
        queue.DiscardAllocator(value, allocator);
        return value;
    }
};
namespace {
constexpr unsigned words = 512;
constexpr unsigned bytes = words * sizeof(uint32_t);
ComPtr<ID3D12Resource> buffer(ID3D12Device *dev, D3D12_HEAP_TYPE type, D3D12_RESOURCE_FLAGS flags) {
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = bytes;
    d.Height = d.MipLevels = d.DepthOrArraySize = d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    d.Flags = flags;
    D3D12_HEAP_PROPERTIES props{};
    props.Type = type;
    props.CreationNodeMask = props.VisibleNodeMask = 1;
    auto state = type == D3D12_HEAP_TYPE_READBACK ? D3D12_RESOURCE_STATE_COPY_DEST
                 : type == D3D12_HEAP_TYPE_UPLOAD ? D3D12_RESOURCE_STATE_GENERIC_READ
                                                  : D3D12_RESOURCE_STATE_COMMON;
    ComPtr<ID3D12Resource> object;
    ASSERT_SUCCEEDED(dev->CreateCommittedResource(&props, D3D12_HEAP_FLAG_NONE, &d, state, nullptr,
                                                  IID_PPV_ARGS(object.GetAddressOf())));
    return object;
}
uint32_t source(unsigned frame, unsigned i) {
    return 0xc0010000u + frame * 97 + i * 7;
}

void test(ID3D12Device *dev) {
    auto &manager = Graphics::g_CommandManager;
    auto &copy = manager.GetCopyQueue();
    auto &compute = manager.GetComputeQueue();
    auto &graphics = manager.GetGraphicsQueue();
    auto upload = buffer(dev, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE);
    auto input = buffer(dev, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_NONE);
    auto output = buffer(dev, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    auto read = buffer(dev, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE);
    D3D12_ROOT_PARAMETER parameters[2]{};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    D3D12_ROOT_SIGNATURE_DESC signature{};
    signature.NumParameters = 2;
    signature.pParameters = parameters;
    ComPtr<ID3DBlob> blob;
    ASSERT_SUCCEEDED(
        D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, blob.GetAddressOf(), nullptr));
    ComPtr<ID3D12RootSignature> root;
    ASSERT_SUCCEEDED(dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                              IID_PPV_ARGS(root.GetAddressOf())));
    ComPtr<ID3D12PipelineState> pso;
    D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline{};
    pipeline.pRootSignature = root.Get();
    pipeline.CS = {code, sizeof(code)};
    ASSERT_SUCCEEDED(dev->CreateComputePipelineState(&pipeline, IID_PPV_ARGS(pso.GetAddressOf())));

    ComPtr<ID3D12QueryHeap> times;
    ComPtr<ID3D12Resource> timing;
    UINT64 frequency = 0;
    if (SUCCEEDED(compute.GetCommandQueue()->GetTimestampFrequency(&frequency))) {
        ASSERT(frequency);
        D3D12_QUERY_HEAP_DESC desc{};
        desc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
        desc.Count = 2;
        ASSERT_SUCCEEDED(dev->CreateQueryHeap(&desc, IID_PPV_ARGS(times.GetAddressOf())));
        timing = buffer(dev, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE);
    }
    ComPtr<ID3D12Fence> gate, done;
    ASSERT_SUCCEEDED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(gate.GetAddressOf())));
    ASSERT_SUCCEEDED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(done.GetAddressOf())));
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    ASSERT(event);
    ID3D12CommandAllocator *prior[3]{};
    D3D12_RANGE empty{};
    unsigned hits = 0, errors = 0;
    constexpr unsigned frames = 4;
    for (unsigned frame = 0; frame < frames; ++frame) {
        uint32_t *data = nullptr;
        ASSERT_SUCCEEDED(upload->Map(0, &empty, reinterpret_cast<void **>(&data)));
        for (unsigned i = 0; i < words; ++i)
            data[i] = source(frame, i);
        upload->Unmap(0, nullptr);

        // Hold the producer until the consumer has been submitted. Waiting
        // on a future value must not block the calling CPU thread.
        const uint64_t target = (1ull << 40) + frame;
        ASSERT_SUCCEEDED(copy.GetCommandQueue()->Wait(gate.Get(), target));
        CommandContext transfer(D3D12_COMMAND_LIST_TYPE_COPY, prior[0], hits);
        transfer->CopyResource(input.Get(), upload.Get());
        uint64_t copied = transfer.execute();

        compute.StallForProducer(copy);
        CommandContext work(D3D12_COMMAND_LIST_TYPE_COMPUTE, prior[1], hits);
        work->SetPipelineState(pso.Get());
        work->SetComputeRootSignature(root.Get());
        work->SetComputeRootShaderResourceView(0, input->GetGPUVirtualAddress());
        work->SetComputeRootUnorderedAccessView(1, output->GetGPUVirtualAddress());
        D3D12_RESOURCE_BARRIER transition{};
        transition.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        transition.Transition = {output.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                 D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
        if (frame % 2 == 0)
            work->ResourceBarrier(1, &transition);
        if (times)
            work->EndQuery(times.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0);
        work->Dispatch(words / 8, 1, 1);
        D3D12_RESOURCE_BARRIER uav{};
        uav.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        uav.UAV.pResource = frame % 2 == 0 ? output.Get() : nullptr;
        work->ResourceBarrier(1, &uav);
        work->Dispatch(words / 8, 1, 1);
        if (times) {
            work->EndQuery(times.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1);
            work->ResolveQueryData(times.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, timing.Get(), 0);
        }
        uint64_t transformed = work.execute();

        graphics.StallForFence(transformed);
        CommandContext finish(D3D12_COMMAND_LIST_TYPE_DIRECT, prior[2], hits);
        finish->CopyResource(read.Get(), output.Get());
        uint64_t visible = finish.execute();
        ASSERT(copied >> 56 == D3D12_COMMAND_LIST_TYPE_COPY &&
               transformed >> 56 == D3D12_COMMAND_LIST_TYPE_COMPUTE &&
               visible >> 56 == D3D12_COMMAND_LIST_TYPE_DIRECT);
        ASSERT_SUCCEEDED(graphics.GetCommandQueue()->Signal(done.Get(), target));
        ASSERT_SUCCEEDED(done->SetEventOnCompletion(target, event));
        ASSERT(WaitForSingleObject(event, 25) == WAIT_TIMEOUT);
        ASSERT_SUCCEEDED(gate->Signal(target));
        ASSERT(WaitForSingleObject(event, 10000) == WAIT_OBJECT_0);
        manager.WaitForFence(visible);
        manager.WaitForFence(transformed);
        manager.WaitForFence(copied);

        ASSERT_SUCCEEDED(read->Map(0, nullptr, reinterpret_cast<void **>(&data)));
        for (unsigned i = 0; i < words; ++i)
            errors += data[i] != (source(frame, i) * 19u + i + 0x40200000u);
        read->Unmap(0, &empty);
        if (times) {
            D3D12_RANGE span{0, 2 * sizeof(UINT64)};
            UINT64 *ticks = nullptr;
            ASSERT_SUCCEEDED(timing->Map(0, &span, reinterpret_cast<void **>(&ticks)));
            ASSERT(ticks[1] >= ticks[0] && ticks[1]);
            std::fprintf(stderr, "compute hz=%llu ticks=%llu\n", (unsigned long long)frequency,
                         (unsigned long long)(ticks[1] - ticks[0]));
            timing->Unmap(0, &empty);
        }
        std::fprintf(stderr, "mini frame=%u queue_fences=%016llx/%016llx/%016llx errors=%u\n", frame,
                     (unsigned long long)copied, (unsigned long long)transformed, (unsigned long long)visible,
                     errors);
    }
    CloseHandle(event);
    std::fprintf(stderr, "mini allocator_reuse=%u/9 words=%u errors=%u\n", hits, words * frames, errors);
    ASSERT(!errors && hits == 3 * (frames - 1));
}
} // namespace
int main() {
    auto lib = GetModuleHandleW(L"d3d12.dll");
    ASSERT(lib && GetProcAddress(lib, "ParallelWinD3D12ObjectV1"));
    ComPtr<ID3D12Device> dev;
    ASSERT_SUCCEEDED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(dev.GetAddressOf())));
    auto &manager = Graphics::g_CommandManager;
    manager.Create(dev.Get());
    test(dev.Get());
    manager.IdleGPU();
    manager.Shutdown();
    ASSERT(!dev.Reset());
    std::fprintf(stderr, "D3D12_MINI_QUEUES_OK\n");
    return 0;
}
