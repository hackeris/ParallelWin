#include "client.hpp"
#include "dxbc.hpp"

#include <d3d11.h>

#include <cstdio>
#include <cstring>

namespace {
bool submit(Client& client)
{
    const u32 submitted = client.flush();
    const auto deadline = GetTickCount64() + 3000;
    while (!client.done(submitted) && !client.lost() && GetTickCount64() < deadline) Sleep(2);
    return client.done(submitted) && !client.lost();
}
}

int main()
{
    if (!LoadLibraryW(L"gdi32.dll")) return 5;
    auto* client = Client::get();
    if (!client) {
        std::puts("PocketNT graphics transport: connect failed");
        return 1;
    }
    constexpr u32 bytes = 4096;
    Locked lock(*client);
    const auto upload = client->take(bytes, gpu::Upload);
    const auto readback = client->take(bytes, gpu::Readback);
    if (!upload || !readback) {
        std::puts("PocketNT graphics transport: arena allocation failed");
        return 2;
    }
    auto* buffer = client->command<gpu::BufferCmd>(gpu::Op::CreateBuffer);
    buffer->id = 1;
    buffer->size_bytes = bytes;
    buffer->at = readback.place();
    buffer->bind = 0;
    buffer->stride = 0;
    client->push();

    for (u32 round = 1; round <= 3; ++round) {
        auto* input = reinterpret_cast<u32*>(client->at(upload));
        for (u32 i = 0; i < bytes / sizeof(*input); ++i) input[i] = i * 2654435761u ^ round;
        auto* copy = client->command<gpu::CopyBufferCmd>(gpu::Op::CopyBuffer);
        copy->to = 1;
        copy->from = 0;
        copy->to_offset = 0;
        copy->from_offset = 0;
        copy->bytes = bytes;
        copy->pad = 0;
        copy->place = upload.place();
        client->push();
        if (!submit(*client)) {
            std::puts("PocketNT graphics transport: Vulkan did not finish the submission");
            return 3;
        }
        if (std::memcmp(input, client->at(readback), bytes) != 0) {
            std::puts("PocketNT graphics transport: readback mismatch");
            return 4;
        }
    }
    std::puts("PocketNT graphics transport: three Vulkan copies verified in Windows");
    constexpr u32 side = 16;
    constexpr u32 stride = side * 4;
    constexpr auto format = DXGI_FORMAT_R8G8B8A8_UNORM;
    auto* image = client->command<gpu::ImageCmd>(gpu::Op::CreateImage);
    *image = {image->op, image->size, 1, format, 2, side, side, 1, 1, 1, 1, D3D11_BIND_RENDER_TARGET, 0, 0};
    client->push();
    auto* view = client->command<gpu::ViewCmd>(gpu::Op::CreateView);
    *view = {view->op, view->size, 1, 1, gpu::ViewKind::Target, format, dxbc::Tex2D, 0, 1, 0, 1, 0, {}, 0};
    client->push();
    auto* clear = client->command<gpu::ClearCmd>(gpu::Op::ClearTarget);
    *clear = {clear->op, clear->size, 1, 0, {.f = {1, 0, 0, 1}}};
    client->push();
    auto* pixels = client->command<gpu::TransferCmd>(gpu::Op::ImageReadback);
    *pixels = {pixels->op, pixels->size, 1, 0, 0, 0, 0, 0, side, side, 1, readback.place(), stride, stride * side, 0};
    client->push();
    if (!submit(*client)) return 6;
    const auto* color = client->at(readback);
    for (u32 y = 0; y < side; ++y) {
        for (u32 x = 0; x < side; ++x) {
            if (std::memcmp(color + y * stride + x * 4, "\xff\x00\x00\xff", 4)) return 7;
        }
    }
    std::puts("PocketNT graphics transport: 256 rendered Vulkan pixels verified in Windows");

    if (client->header().timestamp_frequency) {
        constexpr u32 offset = 2048;
        auto* result = reinterpret_cast<gpu::QueryResult*>(client->at(readback) + offset);
        u64 previous = 0;
        for (int round = 0; round < 3; ++round) {
            result->value[0] = 0;
            auto* query = client->command<gpu::QueryCmd>(gpu::Op::EndQuery);
            *query = {query->op, query->size, 1, static_cast<u32>(gpu::QueryType::Timestamp), readback.place(offset)};
            client->push();
            if (!submit(*client) || !result->value[0] || result->value[0] < previous) return 8;
            previous = result->value[0];
        }
        std::puts("PocketNT graphics transport: three Vulkan timestamp queries verified in Windows");
    }
    return 0;
}
