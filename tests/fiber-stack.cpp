// Each live fiber must have its own reservation, grow across guard pages
// and keep its local data until DeleteFiber runs the FLS callback.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <array>
#include <cstdio>

namespace {
DWORD slot;
void* scheduler;

struct State {
    void* fiber = nullptr;
    void* allocation = nullptr;
    unsigned phase = 0;
    unsigned cleanups = 0;
};

void WINAPI cleanup(void* data)
{
    if (data) ++static_cast<State*>(data)->cleanups;
}

bool valid_stack(State& state, const volatile BYTE* bytes, SIZE_T size)
{
    ULONG_PTR low, high;
    GetCurrentThreadStackLimits(&low, &high);
    const auto address = reinterpret_cast<ULONG_PTR>(bytes);
    if (address < low || address >= high || high - address < size) return false;
    MEMORY_BASIC_INFORMATION memory{};
    if (!VirtualQuery(const_cast<const BYTE*>(bytes), &memory, sizeof(memory))) return false;
    if (memory.State != MEM_COMMIT || memory.Type != MEM_PRIVATE || !memory.AllocationBase) return false;
    if (state.allocation && state.allocation != memory.AllocationBase) return false;
    state.allocation = memory.AllocationBase;
    return true;
}

void WINAPI run_fiber(void* data)
{
    auto& state = *static_cast<State*>(data);
    volatile BYTE bytes[16 * 1024];
    const auto value = static_cast<BYTE>(reinterpret_cast<ULONG_PTR>(&state) >> 3);
    for (size_t i = 0; i < sizeof(bytes); i += 4096) bytes[i] = value;
    if (valid_stack(state, bytes, sizeof(bytes)) && !FlsGetValue(slot) && FlsSetValue(slot, data))
        state.phase = 1;
    SwitchToFiber(scheduler);
    bool intact = FlsGetValue(slot) == data && valid_stack(state, bytes, sizeof(bytes));
    for (size_t i = 0; i < sizeof(bytes); i += 4096) intact &= bytes[i] == value;
    if (intact) state.phase = 2;
    SwitchToFiber(scheduler);
}

bool exercise()
{
    std::array<State, 6> jobs{};
    bool ok = true;
    for (size_t i = 0; i < jobs.size(); ++i) {
        State& job = jobs[i];
        const size_t reserve = size_t{65536} << i;
        job.fiber = CreateFiberEx(4096, reserve, FIBER_FLAG_FLOAT_SWITCH, run_fiber, &job);
        if (!job.fiber) {
            std::printf("CreateFiberEx reserve=%zu error=%lu\n", reserve, GetLastError());
            ok = false;
            break;
        }
        SwitchToFiber(job.fiber);
        ok &= job.phase == 1 && !job.cleanups;
        for (size_t j = 0; j < i; ++j) ok &= jobs[j].allocation != job.allocation;
    }
    for (auto& job : jobs) {
        if (!job.fiber) continue;
        SwitchToFiber(job.fiber);
        ok &= job.phase == 2 && !job.cleanups;
        DeleteFiber(job.fiber);
        ok &= job.cleanups == 1;
    }
    return ok && !FlsGetValue(slot);
}
} // namespace

int main()
{
    scheduler = ConvertThreadToFiber(nullptr);
    if (!scheduler) return 1;
    slot = FlsAlloc(cleanup);
    if (slot == FLS_OUT_OF_INDEXES) return 2;
    bool ok = true;
    for (int i = 0; ok && i < 16; ++i) ok = exercise();
    if (!FlsFree(slot) || !ConvertFiberToThread()) return 3;
    if (!ok) return 4;
    std::puts("FIBER_STACK_OK");
    return 0;
}
