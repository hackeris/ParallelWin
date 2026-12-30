#include "frame_gate.hpp"

#include <atomic>
#include <cassert>
#include <chrono>
#include <thread>

using namespace desktop_probe;
alignas(4096) uint8_t frame[4096];
uint64_t epoch = 2;
bool stable(uint64_t value)
{
    return __atomic_load_n(&epoch, __ATOMIC_SEQ_CST) == value;
}

int main()
{
    assert(!begin_read(frame, 0, stable));
    assert(begin_read(frame, 2, stable));
    assert(!begin_read(frame, 2, stable));
    std::atomic<bool> entered{false};
    std::thread producer([&] {
        begin_write(frame, &epoch);
        entered = true;
    });
    while (stable(2)) std::this_thread::yield();
    // Reproduce a late fence, longer than 200 consecutive 5 ms waits.
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    assert(!entered);
    end_read(frame);
    producer.join();
    assert(entered && stable(3));
    assert(!begin_read(frame, 2, stable));
    __atomic_fetch_add(&epoch, 1, __ATOMIC_RELEASE);
    assert(begin_read(frame, 4, stable));
    end_read(frame);
}
