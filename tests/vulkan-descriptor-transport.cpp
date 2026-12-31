// Count round trips independently of the guest rendering test.
#include "icd_client.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

using namespace pntvk;

namespace {
#define CHECK(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "line %d: %s\n", __LINE__, #condition); std::exit(1); \
} } while (0)

struct Write {
    DescriptorWrite binding;
    DescriptorValue value;
};

struct Transport {
    alignas(Header) u8 page[kHeaderBytes + 1]{};
    u32 updates = 0, allocations = 0, writes = 0;
    u64 device = 0;
    bool fail = false;

    i32 operator()(Escape& call) {
        if (call.op == Escape::Connect) {
            call.p = reinterpret_cast<uintptr_t>(page);
            return 0;
        }
        if (call.op == Escape::Disconnect) return 0;
        CHECK(call.op == Escape::Query);
        auto& q = *reinterpret_cast<QueryBuffer*>(call.p);
        CHECK(q.op == u32(Op::Descriptors) && q.in_size <= kMaxQueryBytes);
        DescriptorReq req{};
        CHECK(q.in_size >= sizeof(req));
        auto* data = reinterpret_cast<const u8*>(q.in_ptr);
        std::memcpy(&req, data, sizeof(req));
        if (req.op == DescriptorOp::Allocate) {
            ++allocations;
            return 0;
        }
        CHECK(req.op == DescriptorOp::Update);
        CHECK(q.out_size == sizeof(DescriptorReply));
        CHECK(req.count && !req.extra && req.device == device);
        CHECK(q.in_size == sizeof(req) + req.count * sizeof(Write));
        for (u32 i = 0; i < req.count; ++i) {
            Write got{};
            std::memcpy(&got, data + sizeof(req) + i * sizeof(got), sizeof(got));
            CHECK(got.binding.set == ++writes && got.value.object == writes + 10);
        }
        ++updates;
        DescriptorReply reply{fail ? -4 : 0, 0};
        std::memcpy(reinterpret_cast<void*>(q.out_ptr), &reply, sizeof(reply));
        q.bytes_written = sizeof(reply);
        return 0;
    }
};
}

int main() {
    Transport host;
    IcdClient client(std::ref(host));
    CHECK(client.connect());
    const auto a = std::make_shared<std::atomic<bool>>(false);
    const auto b = std::make_shared<std::atomic<bool>>(false);
    u32 sequence = 0;
    auto write = [&](u64 device) {
        DescriptorReq req{device, 0, DescriptorOp::Update, 1, 0, 0};
        ++sequence;
        const Write entry{{sequence, 0, 0, 7, 1}, {sequence + 10, 0, 16}};
        std::vector<u8> data(sizeof(req) + sizeof(entry));
        std::memcpy(data.data() + sizeof(req), &entry, sizeof(entry));
        CHECK(client.write_descriptors(req, data, device == 1 ? a : b));
        std::memset(data.data(), 0, data.size());
    };

    // A thread may finish before the queue is submitted on another thread.
    host.device = 1;
    std::thread producer([&] {
        for (unsigned i = 0; i < 512; ++i) {
            if (!(i % 32)) {
                const DescriptorReq req{1, 1, DescriptorOp::Allocate, 1, 0, 0};
                CHECK(client.query(Op::Descriptors, &req, sizeof(req), nullptr, 0));
            }
            write(1);
        }
    });
    producer.join();
    CHECK(host.allocations == 16 && !host.updates);
    client.flush_writes();
    CHECK(host.writes == 512 && host.updates == 1);

    constexpr auto capacity = (kMaxQueryBytes - sizeof(DescriptorReq)) / sizeof(Write);
    for (unsigned i = 0; i <= capacity; ++i) write(1);
    CHECK(host.updates == 2 && host.writes == 512 + capacity);
    write(2);
    CHECK(host.updates == 3 && host.writes == sequence - 1);

    // A failing batch must be reported to its originating logical device.
    host.device = 2;
    host.fail = true;
    write(1);
    CHECK(!a->load() && b->load());
    host.device = 1;
    host.fail = false;
    client.disconnect();
    CHECK(!a->load() && host.updates == 5 && host.writes == sequence);
    std::puts("DESCRIPTOR_TRANSPORT_OK");
}
