#pragma once

#ifdef __OHOS__

#include <memory>
#include <span>

#include "nt.hpp"

namespace pn {

struct ImageCopyRange {
    u32 target_offset;
    u32 file_offset;
    u32 length;
    u32 executable = 0;
    bool operator==(const ImageCopyRange&) const = default;
};

constexpr size_t kImageTemplateMaxRanges = 96;
constexpr u32 kImageTemplateMinBytes = 512 << 10;
constexpr u32 kImageTemplateMaxBytes = 24 << 20;

struct Section;
bool image_templates_enabled();
bool inplace_image_templates_enabled();
// Publish a verified inherited mapping as a guest image without moving its pages.
bool adopt_image_template(const std::shared_ptr<Section>& section, u32 bytes,
                          std::span<const ImageCopyRange> ranges, u64& base);
bool image_template_code_synchronized();
void offer_image_template(int fd, u32 bytes, std::span<const ImageCopyRange> ranges);
bool queue_image_template(int fd, u32 bytes, std::span<const ImageCopyRange> ranges);
bool image_templates_pending();
void load_image_template_chunk();
void discard_pending_image_templates();

NTSTATUS use_image_template(int fd, u64 at, u32 bytes, std::span<const ImageCopyRange> ranges,
                            bool& moved, bool cached_code = false);

}  // namespace pn

#endif
