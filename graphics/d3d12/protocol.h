/* Internal, little-endian, pointer-free wire format. The transport carries
 * exactly one header, followed by a bounded command or readback array. */
#pragma once
#include <stdint.h>
#define PW12_QUERY 0x50573132u
#define PW12_VERSION 1u
#define PW12_MAX_BYTES 65536u
#define PW12_MAX_READ (PW12_MAX_BYTES - 64u)
#define PW12_MAX_COMMANDS 256u
#define PW12_MAX_OBJECTS 192u
#define PW12_MAX_DIMENSION 4096u
#define PW12_QUEUE_LIMIT 8u
#define PW12_MAX_EVENT_SLOTS 64u
#define PW12_MAX_RTV 128u
#define PW12_MAX_INPUT 16u
enum pw12_op {
    PW12_DEVICE = 1,
    PW12_QUEUE,
    PW12_ALLOC,
    PW12_LIST,
    PW12_FENCE,
    PW12_IMAGE,
    PW12_READBACK,
    PW12_HEAP,
    PW12_FOOTPRINT,
    PW12_EXECUTE,
    PW12_SIGNAL,
    PW12_COMPLETED,
    PW12_MAP,
    PW12_FREE,
    PW12_RESET_ALLOC,
    PW12_RESET_LIST,
    PW12_GET_REMOVAL,
    PW12_SIGNAL_CPU,
    PW12_ROOT,
    PW12_GRAPHICS,
    PW12_COMPUTE,
    PW12_UPLOAD,
    PW12_BUFFER,
    PW12_SERIALIZE,
    PW12_PUBLISH,
    PW12_FENCE_ARM,
    PW12_FENCE_EVENTS
};
enum pw12_command {
    PW12_CLEAR = 1,
    PW12_TRANSITION,
    PW12_COPY_TEXTURE,
    PW12_PSO,
    PW12_ROOT_GFX,
    PW12_ROOT_CS,
    PW12_VIEWPORT,
    PW12_SCISSOR,
    PW12_RTV,
    PW12_TOPOLOGY,
    PW12_DRAW,
    PW12_DISPATCH,
    PW12_ADDRESS,
    PW12_COPY_BUFFER,
    PW12_VERTEX_BUFFER
};
struct pw12_element {
    char semantic[32];
    uint32_t index, format, offset, slot, classification, step;
    uint32_t reserved[2];
};
struct pw12_req {
    uint32_t magic, version, op, id;
    uint32_t a[8];
    uint64_t x, y;
};
struct pw12_reply {
    uint32_t magic, version, id;
    int32_t hr;
    uint32_t a[8];
    uint64_t x, y;
};
struct pw12_cmd {
    uint32_t op, id, other, aux;
    uint32_t a[6];
    float rgba[4];
    uint64_t offset;
};
#if defined(__cplusplus)
#define PW12_STATIC_ASSERT static_assert
#else
#define PW12_STATIC_ASSERT _Static_assert
#endif
PW12_STATIC_ASSERT(sizeof(struct pw12_req) == 64, "wire request");
PW12_STATIC_ASSERT(sizeof(struct pw12_reply) == 64, "wire reply");
PW12_STATIC_ASSERT(sizeof(struct pw12_cmd) == 64, "wire command");
PW12_STATIC_ASSERT(sizeof(struct pw12_element) == 64, "vertex element");
