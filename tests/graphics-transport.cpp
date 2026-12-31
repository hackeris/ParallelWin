#include "client.hpp"
#include "dxbc.hpp"

#include <d3d11.h>

#include <algorithm>
#include <array>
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

bool check_arena_growth(Client& client)
{
    constexpr u32 mib = 1u << 20;
    constexpr std::array<u32, 7> sizes{2 * mib, 2 * mib, 4 * mib, 5 * mib, 5 * mib, 12 * mib, 17 * mib};
    std::array<Slice, sizes.size()> uploads{}, readbacks{};
    u32 last_arena = 0;
    for (size_t i = 0; i < sizes.size(); ++i) {
        const u32 size = sizes[i], id = static_cast<u32>(i) + 2;
        auto& upload = uploads[i];
        auto& readback = readbacks[i];
        upload = client.take(size, gpu::Upload);
        readback = client.take(size, gpu::Readback);
        if (!upload || !readback) return false;
        last_arena = std::max({last_arena, upload.arena, readback.arena});
        const u32 first = 0xde000000u | id, last = 0xad000000u | id;
        std::memcpy(client.at(upload), &first, sizeof(first));
        std::memcpy(client.at(upload) + size - sizeof(last), &last, sizeof(last));

        auto* buffer = client.command<gpu::BufferCmd>(gpu::Op::CreateBuffer);
        *buffer = {buffer->op, buffer->size, id, size, readback.place(), 0, 0};
        client.push();
        for (u32 offset : {0u, size - 4}) {
            auto* copy = client.command<gpu::CopyBufferCmd>(gpu::Op::CopyBuffer);
            *copy = {copy->op, copy->size, id, 0, offset, 0, 4, 0, upload.place(offset)};
            client.push();
        }
    }
    if (!submit(client)) return false;
    for (size_t i = 0; i < sizes.size(); ++i) {
        const u32 id = static_cast<u32>(i) + 2;
        u32 first = 0, last = 0;
        std::memcpy(&first, client.at(readbacks[i]), sizeof(first));
        std::memcpy(&last, client.at(readbacks[i]) + sizes[i] - sizeof(last), sizeof(last));
        if (first != (0xde000000u | id) || last != (0xad000000u | id)) return false;

        auto* destroy = client.command<gpu::ObjectCmd>(gpu::Op::DestroyBuffer);
        *destroy = {destroy->op, destroy->size, id, 0};
        client.push();
        client.give(uploads[i]);
        client.give(readbacks[i]);
    }
    if (!submit(client)) return false;
    for (u32 size : sizes) {
        const auto upload = client.take(size, gpu::Upload), readback = client.take(size, gpu::Readback);
        if (!upload || !readback || upload.arena > last_arena || readback.arena > last_arena) return false;
    }
    std::puts("PocketNT graphics transport: arena growth, copies and reuse verified in Windows");
    return true;
}

bool check_image_growth(Client& client, const Slice& readback)
{
    constexpr u32 color_format = DXGI_FORMAT_R8G8B8A8_UNORM;
    constexpr u32 side = 1024, first_id = 2, images = 5;
    for (u32 round = 0; round < 2; ++round) {
        for (u32 i = 0; i < images; ++i) {
            const u32 id = first_id + i, bits = (i + 1) ^ round;
            auto* image = client.command<gpu::ImageCmd>(gpu::Op::CreateImage);
            *image = {image->op, image->size, id, color_format, 2, side, side, 1, 1, 1, 1,
                      D3D11_BIND_RENDER_TARGET, 0, 0};
            client.push();
            auto* view = client.command<gpu::ViewCmd>(gpu::Op::CreateView);
            *view = {view->op, view->size, id, id, gpu::ViewKind::Target, color_format,
                     dxbc::Tex2D, 0, 1, 0, 1, 0, {}, 0};
            client.push();
            auto* clear = client.command<gpu::ClearCmd>(gpu::Op::ClearTarget);
            *clear = {clear->op, clear->size, id, 0,
                      {.f = {float(bits & 1), float((bits >> 1) & 1), float((bits >> 2) & 1), 1}}};
            client.push();
        }
        for (u32 i = 0; i < images; ++i) {
            auto* pixels = client.command<gpu::TransferCmd>(gpu::Op::ImageReadback);
            *pixels = {pixels->op, pixels->size, first_id + i, 0, 0, side - 1, side - 1, 0, 1, 1, 1,
                       readback.place(i * 4), 4, 4, 0};
            client.push();
        }
        if (!submit(client)) return false;
        for (u32 i = 0; i < images; ++i) {
            const u32 id = first_id + i, bits = (i + 1) ^ round;
            const u8 expected[] = {u8(bits & 1 ? 255 : 0), u8(bits & 2 ? 255 : 0), u8(bits & 4 ? 255 : 0), 255};
            if (std::memcmp(client.at(readback) + i * 4, expected, sizeof(expected)) != 0) return false;
            auto* view = client.command<gpu::ObjectCmd>(gpu::Op::DestroyView);
            *view = {view->op, view->size, id, 0};
            client.push();
            auto* image = client.command<gpu::ObjectCmd>(gpu::Op::DestroyImage);
            *image = {image->op, image->size, id, 0};
            client.push();
        }
        if (!submit(client)) return false;
    }
    std::puts("PocketNT graphics transport: image block growth and recreation verified in Windows");
    return true;
}
}

int main(int argc, char** argv)
{
    if (!LoadLibraryW(L"gdi32.dll")) return 5;
    auto* client = Client::get();
    if (!client) {
        std::puts("PocketNT graphics transport: connect failed");
        return 1;
    }
    constexpr u32 bytes = 4096;
    Locked lock(*client);
    LARGE_INTEGER frequency{}, before{}, after{};
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&before);
    const auto upload = client->take(bytes, gpu::Upload);
    const auto readback = client->take(bytes, gpu::Readback);
    QueryPerformanceCounter(&after);
    if (!upload || !readback) {
        std::puts("PocketNT graphics transport: arena allocation failed");
        return 2;
    }
    std::printf("PocketNT graphics transport: first upload and readback allocations %.2f ms\n",
                (after.QuadPart - before.QuadPart) * 1000.0 / frequency.QuadPart);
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
    if (argc > 1 && std::strcmp(argv[1], "growth") == 0) {
        if (!check_arena_growth(*client)) {
            std::puts("PocketNT graphics transport: arena growth or reuse failed");
            return 9;
        }
        if (!check_image_growth(*client, readback)) {
            std::puts("PocketNT graphics transport: image block growth or recreation failed");
            return 10;
        }
    }
    if (argc > 1 && std::strcmp(argv[1], "hold") == 0) {
        std::puts("PocketNT graphics transport: arenas live for memory measurement");
        std::fflush(stdout);
        Sleep(35000);
    }
    return 0;
}
