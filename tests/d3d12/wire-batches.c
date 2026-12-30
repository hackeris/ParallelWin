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
