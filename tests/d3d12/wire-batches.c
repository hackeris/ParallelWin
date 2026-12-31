/* Host-only regression for long command recordings, compact packets, replay
 * and generation checks. Link the native renderer and Vulkan loader. */
#include <protocol.h>
#include <vulkan/vulkan.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>
typedef int (*open_upload_fn)(uint64_t);
extern open_upload_fn ParallelWinD3D12GetUploadV1(void);
typedef struct pw12_req request;
typedef struct pw12_reply response;
typedef struct pw12_cmd command;
typedef struct pw12_range update;
extern int ParallelWinD3D12ProcessV1(PFN_vkGetInstanceProcAddr, const void *, uint32_t, void *, uint32_t *);
extern void ParallelWinD3D12ShutdownV1(void);
#define CHECK(x)                                                                                               \
    do {                                                                                                       \
        if (!(x)) {                                                                                            \
            fprintf(stderr, "FAIL line %u: %s\n", __LINE__, #x);                                               \
            exit(2);                                                                                           \
        }                                                                                                      \
    } while (0)
static union {
    response header;
    uint8_t bytes[PW12_MAX_BYTES];
} result;
static uint32_t length;
static int process(request r, const void *payload, uint32_t size) {
    struct {
        request header;
        uint8_t data[PW12_MAX_READ];
    } packet;
    CHECK(size <= sizeof(packet.data));
    r.magic = PW12_QUERY;
    r.version = PW12_VERSION;
    packet.header = r;
    if (size)
        memcpy(packet.data, payload, size);
    length = sizeof(result);
    return ParallelWinD3D12ProcessV1(vkGetInstanceProcAddr, &packet, sizeof(r) + size, &result, &length);
}
static response issue(request r) {
    CHECK(!process(r, NULL, 0) && length >= sizeof(response));
    CHECK(result.header.magic == PW12_QUERY && result.header.version == PW12_VERSION && result.header.hr == 0);
    return result.header;
}
static uint32_t create(request r) {
    r.id = 1;
    response out = issue(r);
    CHECK(out.id);
    return out.id;
}
static void drop(uint32_t id) {
    issue((request){.op = PW12_FREE, .id = id});
}
static void reject(request r, const void *data, uint32_t size) {
    CHECK(!process(r, data, size) && result.header.hr < 0);
}
static void complete(uint32_t queue, uint32_t fence, unsigned value) {
    issue((request){.op = PW12_SIGNAL, .id = queue, .a = {fence}, .x = value});
    for (unsigned i = 0; i < 5000; i++) {
        uint64_t ready = issue((request){.op = PW12_COMPLETED, .id = fence}).x;
        if (ready == value)
            return;
        CHECK(ready < value);
        usleep(1000);
    }
    CHECK(0);
}
static void accepted(request r, const void *data, uint32_t size) {
    CHECK(!process(r, data, size) && !result.header.hr);
}
static void check_signatures(uint32_t features) {
    CHECK(features & PW12_INDIRECT);
    CHECK(pw12_argument_range(60, 12, 24, 2));
    CHECK(!pw12_argument_range(59, 12, 24, 2));
    CHECK(!pw12_argument_range(64, 13, 24, 2));
    CHECK(!pw12_argument_range(64, UINT64_MAX - 3, 24, 2));
    CHECK(!pw12_argument_range(UINT64_MAX, 0, 24, PW12_MAX_INDIRECT + 1));
    const unsigned action[] = {PW12_DRAW, PW12_DRAW_INDEXED, PW12_DISPATCH};
    const unsigned bytes[] = {16, 20, 12};
    for (unsigned i = 0; i < 3; ++i) {
        request r = {.op = PW12_SIGNATURE, .id = 1, .a = {action[i], bytes[i], 0}};
        drop(create(r));
        r.a[1] -= 4;
        reject(r, NULL, 0);
        r.a[1] += 5;
        reject(r, NULL, 0);
        r.a[1] = 24;
        r.a[2] = 2;
        reject(r, NULL, 0);
    }
    reject((request){.op = PW12_SIGNATURE, .id = 1, .a = {PW12_CLEAR, 24}}, NULL, 0);
}
static void check_color_storage(response caps) {
    enum { typeless = 27, rgba = 28, srgb = 29, bgra = 87, render = 4, uav = 8 };
    struct pw12_color_clear clear = {.format = rgba, .color = {0, 0, 0, 1}};
    request image = {.op = PW12_IMAGE, .id = 1, .a = {17, 5, typeless, render, PW12_COLOR_STORAGE}};
    CHECK(process(image, &clear, sizeof(clear) - 1) < 0);
    if (!(caps.a[7] & PW12_COLOR_UAV)) {
        reject(image, &clear, sizeof(clear));
        return;
    }
    clear.format = bgra;
    reject(image, &clear, sizeof(clear));
    clear.format = rgba;
    image.a[4] = PW12_SAMPLED;
    image.a[3] = 0;
    reject(image, &clear, sizeof(clear));
    image.a[4] = PW12_COLOR_STORAGE;
    image.a[3] = render | uav;
    reject(image, NULL, 0);
    image.a[3] = uav;
    image.a[2] = srgb;
    reject(image, NULL, 0);
    image.a[2] = typeless;
    image.a[5] = create((request){.op = PW12_MEMORY_HEAP, .x = 65536});
    reject(image, &clear, sizeof(clear));
    drop(image.a[5]);
    image.a[5] = 0;
    CHECK(!process(image, &clear, sizeof(clear)) && result.header.hr == 0 && result.header.id);
    uint32_t id = result.header.id;
    uint32_t heap = create((request){.op = PW12_HEAP, .a = {0, 3, PW12_HEAP_VIEWS}});
    issue((request){.op = PW12_WRITE_UAV, .id = heap, .a = {0, id, PW12_UAV_OFFSET}});
    issue((request){.op = PW12_WRITE_SRV, .id = heap, .a = {1, id, rgba}});
    issue((request){.op = PW12_WRITE_SRV, .id = heap, .a = {2, id, srgb}});
    reject((request){.op = PW12_WRITE_SRV, .id = heap, .a = {1, id, bgra}}, NULL, 0);
    drop(heap);
    drop(id);
    puts("D3D12_COLOR_STORAGE_VIEWS_OK");
}
static void check_storage(response caps) {
    enum { rgba = 28, srgb = 29, r32 = 41, uav = 8, copy_src = 0x800 };
    CHECK(!(caps.a[5] & ~caps.a[4]));
    CHECK(caps.a[4] == ((1u << 18) - 1u) || !(caps.a[4] & ~7u));
    /* Compressed blocks and uncompressed pixels with the same byte count
     * have very different row requirements. A 4x4 BC1 occupies 8 bytes. */
    command copy = {.op = PW12_COPY_TEXTURE, .aux = 8, .a = {256}};
    CHECK(pw12_valid_copy(&copy, 4, 4, 8, 0));
    copy.aux |= PW12_COPY_TEXEL;
    CHECK(!pw12_valid_copy(&copy, 4, 4, 8, 0));
    CHECK(!pw12_valid_copy(&copy, 4, 4, 799, 0));
    CHECK(pw12_valid_copy(&copy, 4, 4, 800, 0));
    copy.aux = PW12_COPY_TEXEL | 3;
    CHECK(!pw12_valid_copy(&copy, 4, 4, 1024, 0));
    reject((request){.op = PW12_IMAGE, .id = 1, .a = {4, 4, srgb, uav, PW12_STORAGE}}, NULL, 0);
    reject((request){.op = PW12_IMAGE, .id = 1, .a = {4, 4, rgba, uav, PW12_SAMPLED}}, NULL, 0);
    CHECK(caps.a[7] & PW12_TYPELESS_SRV);
    uint32_t image = create((request){.op = PW12_IMAGE, .a = {4, 4, 27, copy_src, PW12_SAMPLED}});
    uint32_t views_heap = create((request){.op = PW12_HEAP, .a = {0, 2, PW12_HEAP_VIEWS}});
    request srv = {.op = PW12_WRITE_SRV, .id = views_heap, .a = {0, image, rgba}};
    issue(srv);
    srv.a[0] = 1;
    srv.a[2] = srgb;
    issue(srv);
    srv.a[2] = r32;
    reject(srv, NULL, 0);
    srv.a[2] = 0;
    reject(srv, NULL, 0);
    drop(views_heap);
    drop(image);
    puts("D3D12_TYPELESS_VIEWS_OK");
    if (!(caps.a[4] & 1))
        return;
    uint32_t tex = create((request){.op = PW12_IMAGE, .a = {4, 4, r32, uav, PW12_STORAGE}});
    uint32_t plain = create((request){.op = PW12_IMAGE, .a = {4, 4, rgba, copy_src, PW12_SAMPLED}});
    uint32_t heap = create((request){.op = PW12_HEAP, .a = {0, 4, PW12_HEAP_VIEWS}});
    request write = {.op = PW12_WRITE_UAV, .id = heap, .a = {2, tex, PW12_UAV_OFFSET}};
    issue(write);
    write.op = PW12_WRITE_SRV;
    reject(write, NULL, 0);
    write.a[2] = 0;
    issue(write);
    write.op = PW12_WRITE_UAV;
    reject(write, NULL, 0);
    write.a[2] = PW12_UAV_OFFSET;
    write.a[1] = plain;
    reject(write, NULL, 0);
    struct pw12_view_write views[] = {{heap, 0, {tex, PW12_UAV_OFFSET, 0}},
                                      {heap, 1, {plain, PW12_UAV_OFFSET, 0}}};
    request batch = {.op = PW12_WRITE_VIEWS, .id = 1, .a = {2}};
    reject(batch, views, sizeof(views));
    views[1].binding.offset = 0;
    accepted(batch, views, sizeof(views));
    drop(tex);
    reject(batch, views, sizeof(views));
    drop(plain);
    drop(heap);
    puts("D3D12_TYPED_VIEWS_OK");
}
/* Exhaust only CPU fences; leave GPU memory and queue state alone. A
 * failed construction must release its candidate, and recycling a live
 * object's index must never make its old public ID valid again. */
static void check_slots(unsigned limit, unsigned slots, unsigned occupied) {
    uint32_t ids[PW12_MAX_OBJECTS];
    const unsigned count = limit - occupied;
    for (unsigned i = 0; i < count; ++i) {
        ids[i] = create((request){.op = PW12_FENCE, .x = i});
        CHECK(ids[i] % slots < limit);
    }
    reject((request){.op = PW12_FENCE, .id = 1}, NULL, 0);
    for (unsigned i = 0; i < count; i += 3) {
        uint32_t old = ids[i];
        drop(old);
        if (!i)
            reject((request){.op = PW12_QUEUE, .id = 1, .a = {2}}, NULL, 0);
        ids[i] = create((request){.op = PW12_FENCE, .x = i});
        CHECK(ids[i] != old && ids[i] % slots == old % slots);
        if (!i)
            reject((request){.op = PW12_COMPLETED, .id = old}, NULL, 0);
    }
    reject((request){.op = PW12_FENCE, .id = 1}, NULL, 0);
    for (unsigned i = 0; i < count; ++i) {
        CHECK(issue((request){.op = PW12_COMPLETED, .id = ids[i]}).x == i);
        drop(ids[i]);
    }
    printf("slots=%u live=%u recycle=%u\n", slots, limit, (count + 2) / 3);
}
/* Exercise the one-shot handoff with a real shared mapping. The first
 * accepted publish copies into the device upload object. Overwriting the
 * scratch bytes before GPU submission must not alter the snapshot. */
static void check_upload(open_upload_fn open_upload, uint32_t queue, uint32_t alloc, uint32_t fence) {
    uint32_t src = create((request){.op = PW12_UPLOAD, .x = PW12_UPLOAD_BYTES});
    uint32_t dst = create((request){.op = PW12_READBACK, .x = 512});
    request send = {.op = PW12_PUBLISH_SHARED, .id = src, .y = PW12_UPLOAD_BYTES};
    reject(send, NULL, 0);
    CHECK(open_upload(0) < 0);
    CHECK(open_upload(PW12_UPLOAD_BYTES + 4096) < 0);
    int fd = open_upload(PW12_UPLOAD_BYTES);
    CHECK(fd >= 0 && open_upload(PW12_UPLOAD_BYTES) < 0);
    struct stat statbuf;
    CHECK(!fstat(fd, &statbuf) && statbuf.st_size == PW12_UPLOAD_BYTES);
    CHECK(ftruncate(fd, 0) < 0 && ftruncate(fd, PW12_UPLOAD_BYTES * 2u) < 0);
    uint8_t *data = mmap(NULL, PW12_UPLOAD_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    CHECK(data != MAP_FAILED);
    close(fd);
    CHECK(process(send, &src, sizeof(src)) < 0);
    request bad = send;
    bad.y++;
    reject(bad, NULL, 0);
    bad.y = 0;
    reject(bad, NULL, 0);
    bad = send;
    bad.id = dst;
    reject(bad, NULL, 0);
    bad = send;
    bad.x = 1;
    reject(bad, NULL, 0);
    memset(data, 0x4a, PW12_UPLOAD_BYTES);
    issue(send);
    send.a[0] = 256;
    send.a[1] = 17;
    send.x = 3;
    send.y = 33;
    reject(send, NULL, 0);
    send.y = 34;
    memset(data, 0x6c, send.y);
    issue(send);
    memset(data, 0xd1, PW12_UPLOAD_BYTES);
    CHECK(!munmap(data, PW12_UPLOAD_BYTES));
    uint32_t list = create((request){.op = PW12_LIST, .a = {alloc}});
    command copy = {.op = PW12_COPY_BUFFER, .id = src, .other = dst, .a = {512}};
    accepted((request){.op = PW12_EXECUTE, .id = queue, .a = {list, 1}}, &copy, sizeof(copy));
    complete(queue, fence, 4);
    issue((request){.op = PW12_MAP, .id = dst, .y = 512});
    CHECK(length == sizeof(response) + 512);
    for (unsigned i = 0; i < 512; i++)
        CHECK(result.bytes[sizeof(response) + i] == (i % 256 >= 3 && i % 256 < 20 ? 0x6c : 0x4a));
    drop(list);
    drop(dst);
    drop(src);
    reject(send, NULL, 0);
}
/* Invalid query state must never reach the Vulkan command list, and
 * EndQuery in a rejected recording must not initialize a later resolve. */
static void check_query_scope(uint32_t queue, uint32_t alloc, uint32_t read, uint32_t upload,
                              uint32_t features) {
    reject((request){.op = PW12_QUERY_HEAP, .id = 1, .a = {PW12_MAX_QUERIES + 1}}, NULL, 0);
    uint32_t heap = create((request){.op = PW12_QUERY_HEAP, .a = {2}});
    uint32_t list = create((request){.op = PW12_LIST, .a = {alloc}});
    request exec = {.op = PW12_EXECUTE, .id = queue, .a = {list, 1}};
    command begin = {.op = PW12_BEGIN_QUERY, .id = heap, .aux = 1, .a = {0, 1}};
    command end = begin;
    end.op = PW12_END_QUERY;
    command resolve = {.op = PW12_RESOLVE_QUERY, .id = heap, .other = read, .aux = 1, .a = {0, 1}};
    reject(exec, &begin, sizeof(begin));
    reject(exec, &end, sizeof(end));
    reject(exec, &resolve, sizeof(resolve));
    command pair[] = {begin, end};
    pair[1].a[0] = 1;
    exec.a[1] = 2;
    reject(exec, pair, sizeof(pair));
    pair[1] = resolve;
    reject(exec, pair, sizeof(pair));

    command commands[] = {begin, end, resolve};
    exec.a[1] = 3;
    commands[2].offset = 1;
    reject(exec, commands, sizeof(commands));
    commands[2].offset = 0;
    commands[2].a[1] = 2;
    reject(exec, commands, sizeof(commands));
    exec.a[1] = 1;
    reject(exec, &resolve, sizeof(resolve));
    command pred = {.op = PW12_SET_PREDICATION, .id = upload, .offset = 4};
    reject(exec, &pred, sizeof(pred));
    pred.offset = 32;
    reject(exec, &pred, sizeof(pred));
    /* D3D12_QUERY_TYPE_TIMESTAMP is an EndQuery-only point on a
     * D3D12_QUERY_HEAP_TYPE_TIMESTAMP heap, both with different enum IDs. */
    request timestamp = {.op = PW12_QUERY_HEAP, .a = {2, 0, 1}};
    end.aux = 2;
    reject(exec, &end, sizeof(end));
    timestamp.a[2] = 2;
    reject(timestamp, NULL, 0);
    timestamp.a[2] = 1;
    if (features & PW12_TIMESTAMPS) {
        uint32_t timer = create(timestamp);
        begin.id = timer;
        begin.aux = 2;
        reject(exec, &begin, sizeof(begin));
        end.id = timer;
        end.aux = 1;
        reject(exec, &end, sizeof(end));
        resolve.id = timer;
        resolve.aux = 2;
        reject(exec, &resolve, sizeof(resolve));
        drop(timer);
    } else {
        reject(timestamp, NULL, 0);
    }
    drop(list);
    drop(heap);
    puts("D3D12_QUERY_SCOPE_OK");
}
/* The second list sees writes and explicit barriers from the first,
 * but cannot inherit an open query. No work from a rejected group
 * (including the first list) may reach the device. */
static void check_list_groups(uint32_t queue, uint32_t upload, uint32_t read) {
    uint32_t a = create((request){.op = PW12_ALLOC});
    uint32_t b = create((request){.op = PW12_ALLOC});
    uint32_t seed = create((request){.op = PW12_LIST, .a = {a}});
    uint32_t first = create((request){.op = PW12_LIST, .a = {a}});
    uint32_t second = create((request){.op = PW12_LIST, .a = {b}});
    uint32_t fence = create((request){.op = PW12_FENCE});
    uint32_t buf = create((request){.op = PW12_GEOMETRY, .x = 8});
    uint32_t queries = create((request){.op = PW12_QUERY_HEAP, .a = {1}});
    const uint32_t words[] = {0x01020304, 0xa0b0c0d0};
    accepted((request){.op = PW12_PUBLISH, .id = upload}, words, sizeof(words));
    command copy = {.op = PW12_COPY_BUFFER, .id = upload, .other = read, .a = {4}};
    request exec = {.op = PW12_EXECUTE, .id = queue, .a = {seed, 1}};
    accepted(exec, &copy, sizeof(copy));
    complete(queue, fence, 1);
    exec.a[0] = first;
    command boundary = {.op = PW12_NEXT_LIST, .id = second};
    command invalid[] = {copy, boundary};
    invalid[0].offset = 4;
    invalid[1].id = first;
    exec.a[1] = 2;
    reject(exec, invalid, sizeof(invalid));
    invalid[1].id = buf;
    reject(exec, invalid, sizeof(invalid));
    invalid[1] = boundary;
    invalid[1].offset = 1;
    invalid[1].other = b;
    invalid[1].a[1] = 1; /* High half of a stale allocator epoch. */
    reject(exec, invalid, sizeof(invalid));
    complete(queue, fence, 2);
    issue((request){.op = PW12_MAP, .id = read, .y = 4});
    CHECK(length == sizeof(response) + 4 && !memcmp(result.bytes + sizeof(response), words, 4));

    exec.a[1] = 3;
    command query[] = {{.op = PW12_BEGIN_QUERY, .id = queries, .aux = 1, .a = {0, 1}},
                       boundary,
                       {.op = PW12_END_QUERY, .id = queries, .aux = 1, .a = {0, 1}}};
    reject(exec, query, sizeof(query));
    command copies[] = {{.op = PW12_COPY_BUFFER, .id = upload, .other = buf, .offset = 4, .a = {4}},
                        boundary,
                        {.op = PW12_COPY_BUFFER, .id = buf, .other = read, .a = {4}}};
    /* COPY_DEST cannot decay to COMMON inside the group. */
    reject(exec, copies, sizeof(copies));
    command group[] = {copies[0], boundary, {.op = PW12_TRANSITION, .id = buf, .a = {0x400, 0x800}}, copies[2]};
    exec.a[1] = 4;
    accepted(exec, group, sizeof(group));
    complete(queue, fence, 3);
    issue((request){.op = PW12_MAP, .id = read, .y = 4});
    CHECK(length == sizeof(response) + 4 && !memcmp(result.bytes + sizeof(response), words + 1, 4));
    group[3].a[1] = 4;
    reject(exec, group, sizeof(group)); /* Recorded serial cannot change. */
    group[3].a[1] = 0;
    accepted(exec, group, sizeof(group));
    complete(queue, fence, 4);
    response reset = issue((request){.op = PW12_RESET_ALLOC, .id = b});
    reject(exec, group, sizeof(group));
    group[1].other = b;
    group[1].offset = 1;
    group[1].a[0] = (uint32_t)reset.x;
    group[1].a[1] = (uint32_t)(reset.x >> 32);
    accepted(exec, group, sizeof(group));
    complete(queue, fence, 5);
    drop(queries);
    drop(buf);
    drop(fence);
    drop(second);
    drop(first);
    drop(seed);
    drop(b);
    drop(a);
    puts("D3D12_LIST_GROUPS_OK");
}
/* Allocation metadata and queue types must be checked even for requests
 * that do not pass through the PE's interface checks. */
static void check_placements(uint32_t direct, uint32_t upload, uint32_t read) {
    enum { copy_type = 3, color = 28, dest = 0x400, source = 0x800 };
    reject((request){.op = PW12_QUEUE, .id = 1, .a = {0, 9}}, NULL, 0);
    reject((request){.op = PW12_ALLOC, .id = 1, .a = {9}}, NULL, 0);
    reject((request){.op = PW12_MEMORY_HEAP, .id = 1, .x = UINT64_MAX}, NULL, 0);
    struct pw12_allocation bad = {1024, 1024, color, 1, PW12_SMALL_ALIGNMENT};
    reject((request){.op = PW12_ALLOCATIONS, .id = 1, .a = {1}}, &bad, sizeof(bad));

    uint32_t q = create((request){.op = PW12_QUEUE, .a = {0, copy_type}});
    uint32_t a = create((request){.op = PW12_ALLOC, .a = {copy_type}});
    uint32_t b = create((request){.op = PW12_ALLOC});
    uint32_t list = create((request){.op = PW12_LIST, .a = {a}});
    uint32_t other = create((request){.op = PW12_LIST, .a = {b}});
    uint32_t fence = create((request){.op = PW12_FENCE});
    uint32_t heap = create((request){.op = PW12_MEMORY_HEAP, .x = 65536});
    request place = {.op = PW12_IMAGE, .id = 1, .a = {1, 1, color, 0, PW12_SAMPLED, heap}};
    place.y = 1;
    reject(place, NULL, 0);
    place.y = UINT64_MAX;
    reject(place, NULL, 0);
    place.y = 0;
    uint32_t image = create(place);
    reject(place, NULL, 0); /* A live placement occupies the region. */
    drop(image);
    uint32_t replacement = create(place);
    drop(heap);
    reject(place, NULL, 0); /* The public heap ID has expired. */

    request execute = {.op = PW12_EXECUTE, .id = q, .a = {list, 1, 0, 0, a}, .y = 1};
    command alias = {.op = PW12_ALIAS_BARRIER, .id = image};
    reject(execute, &alias, sizeof(alias)); /* Expired image. */
    alias.id = replacement;
    reject((request){.op = PW12_EXECUTE, .id = direct, .a = {list, 1}}, &alias, sizeof(alias));
    reject((request){.op = PW12_EXECUTE, .id = q, .a = {list, 1, 0, 0, b}, .y = 2}, &alias, sizeof(alias));
    command group[] = {alias, {.op = PW12_NEXT_LIST, .id = other, .other = b, .offset = 1}};
    reject((request){.op = PW12_EXECUTE, .id = q, .a = {list, 2, 0, 0, a}, .y = 2}, group, sizeof(group));
    command illegal = {.op = PW12_TRANSITION, .id = replacement, .a = {0, 0x80}};
    execute.y = 3;
    reject(execute, &illegal, sizeof(illegal));
    illegal = (command){.op = PW12_TOPOLOGY, .a = {4}};
    reject(execute, &illegal, sizeof(illegal));

    uint32_t word = 0x25f03d89u;
    accepted((request){.op = PW12_PUBLISH, .id = upload}, &word, sizeof(word));
    command write = {.op = PW12_COPY_TEXTURE, .id = replacement, .other = upload, .a = {256, PW12_COPY_UPLOAD}};
    command fetch = {.op = PW12_COPY_TEXTURE, .id = replacement, .other = read, .a = {256}};
    execute.a[1] = 2;
    execute.y = 4;
    command writes[] = {alias, write};
    accepted(execute, writes, sizeof(writes));
    complete(q, fence, 1);
    request draw = {.op = PW12_EXECUTE, .id = direct, .a = {other, 1, 0, 0, b}, .y = 1};
    accepted(draw, &fetch, sizeof(fetch));
    complete(direct, fence, 2);
    issue((request){.op = PW12_MAP, .id = read, .y = 4});
    CHECK(length == sizeof(response) + 4 && !memcmp(result.bytes + sizeof(response), &word, 4));

    /* Implicit DIRECT reads decay. A DIRECT write, unlike COPY, does
     * not. Both a read and an engine switch need a transition first. */
    draw.y = 2;
    accepted(draw, &write, sizeof(write));
    complete(direct, fence, 3);
    draw.y = 3;
    reject(draw, &fetch, sizeof(fetch));
    execute.y = 5;
    execute.a[1] = 1;
    reject(execute, &write, sizeof(write));
    command barrier = {.op = PW12_TRANSITION, .id = replacement, .a = {dest, source}};
    draw.y = 4;
    accepted(draw, &barrier, sizeof(barrier));
    complete(direct, fence, 4);
    barrier.a[0] = source;
    barrier.a[1] = 0;
    draw.y = 5;
    accepted(draw, &barrier, sizeof(barrier));
    complete(direct, fence, 5);
    execute.y = 6;
    accepted(execute, &write, sizeof(write));
    drop(replacement);
    complete(q, fence, 6);
    drop(list);
    drop(other);
    drop(a);
    drop(b);
    drop(fence);
    drop(q);
    puts("D3D12_PLACEMENTS_OK");
}
static void until_completed(uint32_t fence, uint64_t value) {
    for (unsigned i = 0; i < 5000; ++i) {
        uint64_t completed = issue((request){.op = PW12_COMPLETED, .id = fence}).x;
        if (completed == value)
            return;
        CHECK(completed < value);
        usleep(1000);
    }
    CHECK(0);
}
static void check_async(uint32_t direct, uint32_t upload, uint32_t read) {
    enum { compute_type = 2, copy_type = 3 };
    const uint64_t target = UINT64_C(0x30000000000000f);
    uint32_t gate = create((request){.op = PW12_FENCE});
    uint32_t done = create((request){.op = PW12_FENCE});
    uint32_t ready = create((request){.op = PW12_FENCE});
    uint32_t finished = create((request){.op = PW12_FENCE});
    uint32_t copy = create((request){.op = PW12_QUEUE, .a = {0, copy_type}});
    uint32_t compute = create((request){.op = PW12_QUEUE, .a = {0, compute_type}});
    uint32_t a = create((request){.op = PW12_ALLOC, .a = {copy_type}});
    uint32_t b = create((request){.op = PW12_ALLOC, .a = {compute_type}});
    uint32_t c = create((request){.op = PW12_ALLOC});
    uint32_t first = create((request){.op = PW12_LIST, .a = {a}});
    uint32_t second = create((request){.op = PW12_LIST, .a = {b}});
    uint32_t third = create((request){.op = PW12_LIST, .a = {c}});
    uint32_t buf = create((request){.op = PW12_GEOMETRY, .x = 8});
    uint32_t uav = create((request){.op = PW12_BUFFER, .x = 8, .a = {0, 1}});
    reject((request){.op = PW12_WAIT, .id = gate, .a = {done}, .x = target}, NULL, 0);
    reject((request){.op = PW12_WAIT, .id = copy, .a = {uav}, .x = target}, NULL, 0);
    request work = {.op = PW12_EXECUTE, .id = compute, .a = {second, 1, 0, 0, b}, .y = 1};
    command cmd = {.op = PW12_TOPOLOGY, .a = {4}};
    reject(work, &cmd, sizeof(cmd));
    cmd = (command){.op = PW12_UAV_BARRIER, .id = buf};
    reject(work, &cmd, sizeof(cmd));
    cmd = (command){.op = PW12_TRANSITION, .id = buf, .a = {0, 2}}; /* INDEX_BUFFER */
    reject(work, &cmd, sizeof(cmd));

    uint32_t word = 0x4c01ea2u;
    accepted((request){.op = PW12_PUBLISH, .id = upload}, &word, sizeof(word));
    issue((request){.op = PW12_WAIT, .id = copy, .a = {gate}, .x = target});
    cmd = (command){.op = PW12_COPY_BUFFER, .id = upload, .other = buf, .a = {4}};
    accepted((request){.op = PW12_EXECUTE, .id = copy, .a = {first, 1}}, &cmd, sizeof(cmd));
    issue((request){.op = PW12_SIGNAL, .id = copy, .a = {ready}, .x = target});
    cmd = (command){.op = PW12_COPY_BUFFER, .id = buf, .other = uav, .a = {4}};
    reject(work, &cmd, sizeof(cmd)); /* The producer is still blocked. */
    issue((request){.op = PW12_WAIT, .id = compute, .a = {ready}, .x = target});
    accepted(work, &cmd, sizeof(cmd));
    issue((request){.op = PW12_SIGNAL, .id = compute, .a = {finished}, .x = target});
    cmd = (command){.op = PW12_COPY_BUFFER, .id = uav, .other = read, .a = {4}};
    request finish = {.op = PW12_EXECUTE, .id = direct, .a = {third, 1}};
    issue((request){.op = PW12_WAIT, .id = direct, .a = {ready}, .x = target});
    reject(finish, &cmd, sizeof(cmd)); /* Waiting on COPY alone is insufficient. */
    issue((request){.op = PW12_WAIT, .id = direct, .a = {finished}, .x = target});
    accepted(finish, &cmd, sizeof(cmd));
    issue((request){.op = PW12_SIGNAL, .id = direct, .a = {done}, .x = target});
    CHECK(!issue((request){.op = PW12_COMPLETED, .id = done}).x);
    issue((request){.op = PW12_SIGNAL_CPU, .id = gate, .x = target});
    until_completed(done, target);
    issue((request){.op = PW12_MAP, .id = read, .y = 4});
    CHECK(length == sizeof(response) + 4 && !memcmp(result.bytes + sizeof(response), &word, 4));

    /* Queue Release must not join the worker while a future Wait is
     * pending. Signal the gate only after destroying the public queue. */
    issue((request){.op = PW12_WAIT, .id = copy, .a = {gate}, .x = target + 1});
    issue((request){.op = PW12_SIGNAL, .id = copy, .a = {done}, .x = target + 1});
    drop(copy);
    issue((request){.op = PW12_SIGNAL_CPU, .id = gate, .x = target + 1});
    until_completed(done, target + 1);
    drop(first);
    drop(second);
    drop(third);
    drop(a);
    drop(b);
    drop(c);
    drop(uav);
    drop(buf);
    drop(done);
    drop(ready);
    drop(finished);
    drop(gate);
    drop(compute);
    puts("D3D12_ASYNC_QUEUES_OK");
}
int main(int argc, char **argv) {
    const unsigned chunk = PW12_PACKET_COMMANDS;
    int legacy = argc == 2 && !strcmp(argv[1], "--legacy");
    int base = argc == 2 && !strcmp(argv[1], "--base");
    CHECK(argc == 1 || legacy || base);
    const unsigned slots = legacy ? PW12_LEGACY_SLOTS : base ? PW12_BASE_SLOTS : PW12_OBJECT_SLOTS;
    const unsigned limit = legacy ? PW12_LEGACY_OBJECTS : base ? PW12_BASE_OBJECTS : PW12_MAX_OBJECTS;
    open_upload_fn open_upload = legacy || base ? NULL : ParallelWinD3D12GetUploadV1();
    CHECK(!open_upload || open_upload(PW12_UPLOAD_BYTES) < 0);
    response device =
        issue((request){.op = PW12_DEVICE,
                        .a = {0xb000, legacy ? 0 : PW12_BASE_SLOTS, legacy || base ? 0 : PW12_OBJECT_SLOTS}});
    CHECK(device.id == 1 && device.x == slots && device.a[5] & PW12_LONG_LISTS &&
          device.a[5] & PW12_PACKED_LISTS);
    CHECK(!!(device.a[5] & PW12_SHARED_UPLOAD) == !!open_upload);
    CHECK(device.a[5] & PW12_DEVICE_CAPS);
    response caps = issue((request){.op = PW12_DEVICE_INFO, .id = device.id});
    CHECK(device.a[7] <= PW12_BASE_HEAP && caps.a[6] >= device.a[7] && caps.a[6] <= PW12_MAX_HEAP);
    CHECK(caps.a[6] == device.a[7] || device.a[7] == PW12_BASE_HEAP);
    reject((request){.op = PW12_HEAP, .id = 1, .a = {0, caps.a[6] + 1, PW12_HEAP_VIEWS}}, NULL, 0);
    reject((request){.op = PW12_HEAP, .id = 1, .a = {0, PW12_MAX_RTV + 1, PW12_HEAP_RTV}}, NULL, 0);
    CHECK(caps.a[0] == 0x51 || caps.a[0] == 0x60);
    CHECK((!caps.a[1] && !caps.a[2] && !caps.a[3]) ||
          (caps.a[0] == 0x60 && caps.a[1] && caps.a[1] <= caps.a[2]));
    reject((request){.op = PW12_DEVICE_INFO, .id = 0}, NULL, 0);
    check_color_storage(caps);
    check_storage(caps);
    check_signatures(device.a[5]);
    CHECK(caps.a[7] & PW12_BUFFER_DENY_SRV);
    CHECK(caps.a[7] & PW12_LARGE_UAV_BUFFERS);
    drop(create((request){.op = PW12_BUFFER, .x = 1024 * 1024, .a = {0, 1}}));
    reject((request){.op = PW12_BUFFER, .id = 1, .x = PW12_MAX_UPLOAD + 1}, NULL, 0);
    drop(create((request){.op = PW12_UPLOAD, .x = 262144, .a = {0, 0, 8}}));
    drop(create((request){.op = PW12_READBACK, .x = 262144, .a = {0, 0, 8}}));
    drop(create((request){.op = PW12_GEOMETRY, .x = 262144, .a = {0, 0, 8}}));
    reject((request){.op = PW12_GEOMETRY, .id = 1, .x = 16, .a = {0x40, 0, 8}}, NULL, 0);
    reject((request){.op = PW12_UPLOAD, .id = 1, .x = 16, .a = {0, 0, 4}}, NULL, 0);
    reject((request){.op = PW12_BUFFER, .id = 1, .x = 16, .a = {0, 0, 8}}, NULL, 0);
    uint32_t queue = create((request){.op = PW12_QUEUE});
    uint32_t alloc = create((request){.op = PW12_ALLOC});
    uint32_t list = create((request){.op = PW12_LIST, .a = {alloc}});
    uint32_t fence = create((request){.op = PW12_FENCE});
    uint32_t upload = create((request){.op = PW12_UPLOAD, .x = 32});
    uint32_t read = create((request){.op = PW12_READBACK, .x = 8});

    CHECK(device.a[5] & PW12_OCCLUSION_QUERIES);
    check_query_scope(queue, alloc, read, upload, device.a[5]);
    CHECK(device.a[5] & PW12_LIST_GROUPS);
    check_list_groups(queue, upload, read);
    CHECK((device.a[5] & (PW12_COPY_QUEUES | PW12_PLACED_TEXTURES)) ==
          (PW12_COPY_QUEUES | PW12_PLACED_TEXTURES));
    check_placements(queue, upload, read);

    // A staged command list is invisible until the final EXECUTE. Exercise
    // two full chunks and one copy with its inline, mutable upload data.
    static command prefix[PW12_PACKET_COMMANDS];
    for (unsigned i = 0; i < chunk; ++i)
        prefix[i] = (command){.op = PW12_TOPOLOGY, .a = {4}};
    struct {
        command copy;
        update range;
        uint32_t word;
    } tail = {.copy = {.op = PW12_COPY_BUFFER, .id = upload, .other = read, .a = {4, 4}, .offset = 12},
              .range = {upload, 12, 4},
              .word = 0x12345678};
    request chunk0 = {.op = PW12_RECORD_CHUNK, .id = queue, .a = {list, 2 * chunk + 1, 0, 0, alloc}, .y = 1};
    request chunk1 = chunk0;
    chunk1.a[6] = chunk;
    request submit = {
        .op = PW12_EXECUTE, .id = queue, .a = {list, 2 * chunk + 1, 1, 4, alloc, 0, 2 * chunk}, .y = 1};
    reject(submit, &tail, sizeof(tail));
    reject(chunk1, prefix, sizeof(prefix));
    CHECK(process(chunk0, prefix, sizeof(prefix) - 1) < 0);
    request bad = chunk1;
    bad.a[6] = 1;
    CHECK(process(bad, prefix, sizeof(prefix)) < 0);
    bad = chunk0;
    bad.a[1] = PW12_MAX_COMMANDS + 1;
    CHECK(process(bad, prefix, sizeof(prefix)) < 0);
    bad = chunk0;
    bad.a[7] = sizeof(prefix);
    CHECK(process(bad, prefix, sizeof(prefix)) < 0);
    accepted(chunk0, prefix, sizeof(prefix));
    reject(submit, &tail, sizeof(tail));
    accepted(chunk0, prefix, sizeof(prefix));
    bad = chunk1;
    ++bad.y;
    reject(bad, prefix, sizeof(prefix));
    reject(chunk1, prefix, sizeof(prefix));
    accepted(chunk0, prefix, sizeof(prefix));
    accepted(chunk1, prefix, sizeof(prefix));
    bad = submit;
    ++bad.a[4];
    reject(bad, &tail, sizeof(tail));

    // A different recording of the same length must never reuse a prefix.
    for (unsigned pass = 1; pass <= 2; ++pass) {
        accepted(chunk0, prefix, sizeof(prefix));
        issue((request){.op = PW12_GET_REMOVAL, .id = 1});
        accepted(chunk1, prefix, sizeof(prefix));
        tail.word += 1;
        accepted(submit, &tail, sizeof(tail));
        if (pass == 1)
            check_slots(limit, slots, 6);
        complete(queue, fence, pass);
        issue((request){.op = PW12_MAP, .id = read, .x = 4, .y = 4});
        CHECK(length == sizeof(response) + 4 && !memcmp(result.bytes + sizeof(response), &tail.word, 4));
        reject(submit, &tail, sizeof(tail));
    }

    // Encode the same list as one compact packet, preserving replay
    // identity and mutable upload data. Words 4 and 14 carry a[0] and offset.
    struct {
        uint32_t words[4 * PW12_PACKET_COMMANDS + 6];
        update range;
        uint32_t word;
    } encoded = {.range = {upload, 12, 4}, .word = 0x78563412};
    for (unsigned i = 0; i < chunk * 2; ++i) {
        encoded.words[i * 2] = PW12_TOPOLOGY | (1u << 20);
        encoded.words[i * 2 + 1] = 4;
    }
    const uint32_t copy[] = {PW12_COPY_BUFFER | (1u << 17) | (1u << 18) | (1u << 20) | (1u << 21) | (1u << 30),
                             upload,
                             read,
                             4,
                             4,
                             12};
    memcpy(encoded.words + 4 * chunk, copy, sizeof(copy));
    request packed = submit;
    packed.a[6] = 0;
    packed.a[7] = sizeof(encoded.words);
    CHECK(process(packed, &encoded, sizeof(encoded) - 1) < 0);
    bad = packed;
    bad.a[6] = chunk;
    CHECK(process(bad, &encoded, sizeof(encoded)) < 0);
    bad = packed;
    bad.a[7] = UINT32_MAX;
    CHECK(process(bad, &encoded, sizeof(encoded)) < 0);
    encoded.words[0] |= 1u << 16; // reserved
    reject(packed, &encoded, sizeof(encoded));
    encoded.words[0] ^= 1u << 16;
    encoded.words[4 * chunk] |= 1u << 31; // reads beyond encoded data
    reject(packed, &encoded, sizeof(encoded));
    encoded.words[4 * chunk] ^= 1u << 31;
    encoded.words[1] = 2; // valid different topology, stale serial
    reject(packed, &encoded, sizeof(encoded));
    encoded.words[1] = 4;
    accepted(packed, &encoded, sizeof(encoded));
    complete(queue, fence, 3);
    issue((request){.op = PW12_MAP, .id = read, .x = 4, .y = 4});
    CHECK(length == sizeof(response) + 4 && !memcmp(result.bytes + sizeof(response), &encoded.word, 4));

    // A stale list ID cannot be revived by a pending request.
    accepted(chunk0, prefix, sizeof(prefix));
    accepted(chunk1, prefix, sizeof(prefix));
    drop(list);
    uint32_t next = create((request){.op = PW12_LIST, .a = {alloc}});
    CHECK(next != list);
    reject(submit, &tail, sizeof(tail));
    drop(next);
    CHECK(device.a[5] & PW12_ASYNC_QUEUES);
    check_async(queue, upload, read);
    if (open_upload)
        check_upload(open_upload, queue, alloc, fence);
    drop(read);
    drop(upload);
    drop(fence);
    drop(alloc);
    drop(queue);
    ParallelWinD3D12ShutdownV1();
    puts("D3D12_BATCHES_OK");
    return 0;
}
