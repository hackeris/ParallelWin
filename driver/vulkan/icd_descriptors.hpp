// Vulkan 1.0 descriptor and texture ABI. No pointer-bearing Vulkan struct
// crosses a process boundary, including immutable samplers and writes.
struct VkSamplerCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t magFilter, minFilter, mipmapMode, addressModeU, addressModeV, addressModeW;
    float mipLodBias;
    VkBool32 anisotropyEnable;
    float maxAnisotropy;
    VkBool32 compareEnable;
    uint32_t compareOp;
    float minLod, maxLod;
    uint32_t borderColor;
    VkBool32 unnormalizedCoordinates;
};
struct VkBufferViewCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint64_t buffer;
    uint32_t format;
    VkDeviceSize offset, range;
};
struct VkDescriptorSetLayoutBindingAbi {
    uint32_t binding, descriptorType, descriptorCount;
    VkFlags stageFlags;
    const uint64_t* pImmutableSamplers;
};
struct VkDescriptorSetLayoutCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t bindingCount;
    const VkDescriptorSetLayoutBindingAbi* pBindings;
};
struct VkDescriptorPoolSizeAbi { uint32_t type, descriptorCount; };
struct VkDescriptorPoolCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t maxSets, poolSizeCount;
    const VkDescriptorPoolSizeAbi* pPoolSizes;
};
struct VkDescriptorSetAllocateInfoAbi {
    uint32_t sType;
    const void* pNext;
    uint64_t descriptorPool;
    uint32_t descriptorSetCount;
    const uint64_t* pSetLayouts;
};
struct VkDescriptorImageInfoAbi {
    uint64_t sampler, imageView;
    uint32_t imageLayout;
};
struct VkDescriptorBufferInfoAbi {
    uint64_t buffer;
    VkDeviceSize offset, range;
};
struct VkWriteDescriptorSetAbi {
    uint32_t sType;
    const void* pNext;
    uint64_t dstSet;
    uint32_t dstBinding, dstArrayElement, descriptorCount, descriptorType;
    const VkDescriptorImageInfoAbi* pImageInfo;
    const VkDescriptorBufferInfoAbi* pBufferInfo;
    const uint64_t* pTexelBufferView;
};
struct VkCopyDescriptorSetAbi {
    uint32_t sType;
    const void* pNext;
    uint64_t srcSet;
    uint32_t srcBinding, srcArrayElement;
    uint64_t dstSet;
    uint32_t dstBinding, dstArrayElement, descriptorCount;
};

struct DescriptorQuery : ObjectQuery {
    pntvk::DescriptorReq header;

    DescriptorQuery(VkInstance device, pntvk::DescriptorOp op, uint64_t object = 0)
        : header{handle_of(device), object, op, 0, 0, 0} {
        bytes.resize(sizeof(header));
    }

    VkResult submit(uint64_t* out = nullptr, uint32_t count = 0) {
        using namespace pntvk;
        if (count && !out) return VK_ERROR_INITIALIZATION_FAILED;
        if (out) std::fill_n(out, count, uint64_t(0));
        if (status != VK_SUCCESS) return status;
        if (!header.device) return VK_ERROR_INITIALIZATION_FAILED;
        if (count > (kMaxQueryBytes - sizeof(DescriptorReply)) / sizeof(uint64_t)) return VK_ERROR_OUT_OF_HOST_MEMORY;
        std::memcpy(bytes.data(), &header, sizeof(header));
        const uint32_t size = sizeof(DescriptorReply) + count * sizeof(uint64_t);
        std::vector<uint8_t> response(size);
        const VkResult rc = send(Op::Descriptors, response.data(), size);
        if (rc != VK_SUCCESS) return rc;
        DescriptorReply reply{};
        std::memcpy(&reply, response.data(), sizeof(reply));
        if (reply.result == VK_SUCCESS && count)
            std::memcpy(out, response.data() + sizeof(reply), count * sizeof(uint64_t));
        return reply.result;
    }
};

VkResult VKAPI_CALL pnt_vkCreateSampler(VkInstance device, const VkSamplerCreateInfoAbi* ci, const void*, uint64_t* out) {
    if (!device || !ci || !out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = 0;
    if (ci->flags || (ci->anisotropyEnable && !static_cast<DeviceObject*>(device)->enabled.samplerAnisotropy) ||
        ci->magFilter > 1 || ci->minFilter > 1 || ci->mipmapMode > 1 ||
        ci->addressModeU > 3 || ci->addressModeV > 3 || ci->addressModeW > 3)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    DescriptorQuery query(device, pntvk::DescriptorOp::CreateSampler);
    query.append(pntvk::SamplerWire{ci->magFilter, ci->minFilter, ci->mipmapMode, ci->addressModeU, ci->addressModeV,
                                    ci->addressModeW, ci->mipLodBias, ci->compareEnable, ci->compareOp,
                                    ci->minLod, ci->maxLod, ci->borderColor, ci->unnormalizedCoordinates,
                                    ci->anisotropyEnable, ci->anisotropyEnable ? ci->maxAnisotropy : 1.0f});
    return query.submit(out, 1);
}

VkResult VKAPI_CALL pnt_vkCreateBufferView(VkInstance device, const VkBufferViewCreateInfoAbi* ci, const void*, uint64_t* out) {
    if (!device || !ci || !out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = 0;
    if (ci->flags) return VK_ERROR_FEATURE_NOT_PRESENT;
    DescriptorQuery query(device, pntvk::DescriptorOp::CreateBufferView, ci->buffer);
    query.append(pntvk::BufferViewWire{ci->offset, ci->range, ci->format, 0});
    return query.submit(out, 1);
}

struct VkDescriptorSetLayoutSupportAbi {
    uint32_t sType;
    void* pNext;
    VkBool32 supported;
};

// Layout creation and support queries share the same wire representation.
// Empty bindings are reserved holes and consume no descriptor slots.
VkResult layout_request(VkInstance device, const VkDescriptorSetLayoutCreateInfoAbi* ci, uint64_t* out) {
    using namespace pntvk;
    if (!device || !ci || (ci->bindingCount && !ci->pBindings)) return VK_ERROR_INITIALIZATION_FAILED;
    const bool push = ci->flags == 1;  // VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR
    if (ci->flags && (!push || !(static_cast<DeviceObject*>(device)->extensions & kPushDescriptor)))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    DescriptorQuery query(device, out ? DescriptorOp::CreateLayout : DescriptorOp::QueryLayout);
    query.header.flags = ci->flags;
    uint32_t slots = 0;
    for (uint32_t i = 0; i < ci->bindingCount; ++i) {
        const auto& b = ci->pBindings[i];
        if (!b.descriptorCount) continue;
        if (!supported_descriptor(b.descriptorType)) return VK_ERROR_FEATURE_NOT_PRESENT;
        if (push && (b.descriptorType == 8 || b.descriptorType == 9 || b.descriptorCount > kMaxPushDescriptors - slots))
            return VK_ERROR_FEATURE_NOT_PRESENT;
        if (b.descriptorCount > kMaxSlotsPerSet - slots) return VK_ERROR_OUT_OF_HOST_MEMORY;
        slots += b.descriptorCount;
        ++query.header.count;
        const bool immutable = b.descriptorType <= 1 && b.pImmutableSamplers;
        query.append(LayoutBindingWire{b.binding, b.descriptorType, b.descriptorCount, b.stageFlags, immutable});
        if (immutable) query.append_bytes(b.pImmutableSamplers, uint64_t(b.descriptorCount) * sizeof(uint64_t));
        if (query.status != VK_SUCCESS) return query.status;
    }
    return query.submit(out, out ? 1 : 0);
}

void VKAPI_CALL pnt_vkGetDescriptorSetLayoutSupportKHR(VkInstance device, const VkDescriptorSetLayoutCreateInfoAbi* ci,
                                                      VkDescriptorSetLayoutSupportAbi* out) {
    if (!out) return;
    const auto* dev = static_cast<const DeviceObject*>(device);
    out->supported = dev && (dev->extensions & pntvk::kMaintenance3) && layout_request(device, ci, nullptr) == VK_SUCCESS;
}

VkResult VKAPI_CALL pnt_vkCreateDescriptorSetLayout(VkInstance device, const VkDescriptorSetLayoutCreateInfoAbi* ci,
                                                   const void*, uint64_t* out) {
    if (!out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = 0;
    const auto rc = layout_request(device, ci, out);
    if (rc == VK_SUCCESS) {
        DescriptorLayout budget{};
        budget.sets = 1;
        budget.push = ci->flags != 0;
        for (uint32_t i = 0; i < ci->bindingCount; ++i) {
            const auto& item = ci->pBindings[i];
            if (item.descriptorCount) budget.add(item.descriptorType, item.descriptorCount);
            if (item.descriptorCount && item.descriptorType <= 1 && item.pImmutableSamplers)
                budget.immutable.push_back(item.binding);
        }
        auto& cache = static_cast<DeviceObject*>(device)->descriptors;
        std::lock_guard guard(cache.mutex);
        cache.layouts.emplace(*out, std::move(budget));
    }
    return rc;
}

VkResult VKAPI_CALL pnt_vkCreateDescriptorPool(VkInstance device, const VkDescriptorPoolCreateInfoAbi* ci,
                                              const void*, uint64_t* out) {
    if (!device || !ci || !out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = 0;
    if (ci->flags & ~1u) return VK_ERROR_FEATURE_NOT_PRESENT;
    DescriptorQuery query(device, pntvk::DescriptorOp::CreatePool);
    query.header.flags = ci->flags;
    query.header.extra = ci->maxSets;
    query.header.count = ci->poolSizeCount;
    static_assert(sizeof(VkDescriptorPoolSizeAbi) == 8);
    query.append_bytes(ci->pPoolSizes, uint64_t(ci->poolSizeCount) * sizeof(VkDescriptorPoolSizeAbi));
    if (query.status != VK_SUCCESS || ci->flags || ci->maxSets < 32 ||
        ci->maxSets > UINT32_MAX - DescriptorStock::limit) return query.submit(out, 1);

    DescriptorStock stock{};
    stock.capacity.sets = ci->maxSets;
    stock.extra.sets = std::min(ci->maxSets / 8, DescriptorStock::limit);
    for (uint32_t i = 0; i < ci->poolSizeCount; ++i) {
        const auto& item = ci->pPoolSizes[i];
        if (!stock.capacity.add(item.type, item.descriptorCount)) return query.submit(out, 1);
    }
    for (uint32_t i = 0; i < DescriptorBudget::types; ++i) {
        const auto n = stock.capacity.slots[i];
        if (n > UINT32_MAX - DescriptorStock::limit) return query.submit(out, 1);
        stock.extra.slots[i] = std::min(n / 8, DescriptorStock::limit);
    }
    auto enlarged = query;
    enlarged.header.extra += stock.extra.sets;
    enlarged.header.count = 0;
    enlarged.bytes.resize(sizeof(enlarged.header));
    for (uint32_t i = 0; i < DescriptorBudget::types; ++i) {
        if (!stock.capacity.slots[i]) continue;
        enlarged.append(VkDescriptorPoolSizeAbi{i, stock.capacity.slots[i] + stock.extra.slots[i]});
        ++enlarged.header.count;
    }
    const VkResult rc = enlarged.submit(out, 1);
    if (rc == VK_ERROR_DEVICE_LOST) return rc;
    if (rc != VK_SUCCESS) return query.submit(out, 1);
    stock.reset();
    auto& cache = static_cast<DeviceObject*>(device)->descriptors;
    std::lock_guard guard(cache.mutex);
    cache.pools.emplace(*out, stock);
    return VK_SUCCESS;
}

VkResult VKAPI_CALL pnt_vkAllocateDescriptorSets(VkInstance device, const VkDescriptorSetAllocateInfoAbi* ai, uint64_t* out) {
    if (!device || !ai || !out || !ai->descriptorPool || !ai->descriptorSetCount) return VK_ERROR_INITIALIZATION_FAILED;
    // A failed allocation must not expose partial results. Keep one public
    // request atomic even for pools which do not permit individual frees.
    if (!ai->pSetLayouts || ai->descriptorSetCount >
        (pntvk::kMaxQueryBytes - sizeof(pntvk::DescriptorReq)) / sizeof(uint64_t)) {
        std::fill_n(out, ai->descriptorSetCount, uint64_t(0));
        return ai->pSetLayouts ? VK_ERROR_OUT_OF_HOST_MEMORY : VK_ERROR_INITIALIZATION_FAILED;
    }
    auto allocate = [&](const uint64_t* layouts, uint32_t n, uint64_t* result) {
        DescriptorQuery query(device, pntvk::DescriptorOp::Allocate, ai->descriptorPool);
        query.header.count = n;
        query.append_bytes(layouts, uint64_t(n) * sizeof(uint64_t));
        return query.submit(result, n);
    };

    auto* dev = static_cast<DeviceObject*>(device);
    auto& cache = dev->descriptors;
    const uint64_t layout = ai->pSetLayouts[0];
    // The caller externally synchronizes the pool. Its node stays stable
    // through rehash while other threads create or use unrelated pools.
    DescriptorStock* stock = nullptr;
    DescriptorBudget cost{};
    cost.sets = ai->descriptorSetCount;
    {
        std::lock_guard guard(cache.mutex);
        auto it = cache.pools.find(ai->descriptorPool);
        if (it != cache.pools.end()) {
            stock = &it->second;
            for (uint32_t i = 0; i < cost.sets; ++i) {
                auto spec = cache.layouts.find(ai->pSetLayouts[i]);
                if (spec == cache.layouts.end()) {
                    std::fill_n(out, cost.sets, uint64_t(0));
                    return VK_ERROR_INITIALIZATION_FAILED;
                }
                for (uint32_t k = 0; k < DescriptorBudget::types; ++k)
                    cost.slots[k] += spec->second.slots[k];
            }
        }
    }
    if (!stock) return allocate(ai->pSetLayouts, cost.sets, out);
    const uint32_t remaining = stock->remaining.fits(cost);
    if (!remaining) {
        std::fill_n(out, cost.sets, uint64_t(0));
        constexpr VkResult out_of_pool_memory = -1000069000;  // VK_ERROR_OUT_OF_POOL_MEMORY_KHR
        constexpr VkResult out_of_device_memory = -2;
        return dev->extensions & pntvk::kMaintenance1 ? out_of_pool_memory : out_of_device_memory;
    }
    if (cost.sets == 1) {
        if (stock->available && stock->layout == layout) {
            auto* c = get_client();
            if (!c || !c->connected() || dev->update_failed->load()) {
                *out = 0;
                return VK_ERROR_DEVICE_LOST;
            }
            *out = stock->ready[--stock->available];
            stock->remaining.consume(cost);
            return VK_SUCCESS;
        }
        if (!stock->available) {
            if (stock->layout != layout) stock->batch = 1;
            else stock->batch = std::min(stock->batch * 2, DescriptorStock::limit);
            stock->layout = layout;
            const auto n = std::min({stock->batch, remaining, 1 + stock->extra.fits(cost)});
            if (n > 1) {
                uint64_t layouts[DescriptorStock::limit];
                std::fill_n(layouts, n, layout);
                const auto rc = allocate(layouts, n, stock->ready);
                if (rc == VK_SUCCESS) {
                    stock->available = n - 1;
                    *out = stock->ready[n - 1];
                    stock->remaining.consume(cost);
                    return VK_SUCCESS;
                }
                if (rc == VK_ERROR_DEVICE_LOST) {
                    *out = 0;
                    return rc;
                }
                stock->batch = 1;
            }
        }
    }
    const auto rc = allocate(ai->pSetLayouts, cost.sets, out);
    if (rc == VK_SUCCESS) stock->remaining.consume(cost);
    return rc;
}

VkResult VKAPI_CALL pnt_vkFreeDescriptorSets(VkInstance device, uint64_t pool, uint32_t count, const uint64_t* sets) {
    DescriptorQuery query(device, pntvk::DescriptorOp::Free, pool);
    query.header.count = count;
    query.append_bytes(sets, uint64_t(count) * sizeof(uint64_t));
    return query.submit();
}

VkResult VKAPI_CALL pnt_vkResetDescriptorPool(VkInstance device, uint64_t pool, VkFlags flags) {
    if (flags) return VK_ERROR_FEATURE_NOT_PRESENT;
    const auto rc = DescriptorQuery(device, pntvk::DescriptorOp::ResetPool, pool).submit();
    if (rc == VK_SUCCESS) {
        auto& cache = static_cast<DeviceObject*>(device)->descriptors;
        std::lock_guard guard(cache.mutex);
        auto it = cache.pools.find(pool);
        if (it != cache.pools.end()) it->second.reset();
    }
    return rc;
}

void VKAPI_CALL pnt_vkDestroySampler(VkInstance device, uint64_t sampler, const void*) {
    if (sampler) DescriptorQuery(device, pntvk::DescriptorOp::DestroySampler, sampler).submit();
}
void VKAPI_CALL pnt_vkDestroyBufferView(VkInstance device, uint64_t view, const void*) {
    if (view) DescriptorQuery(device, pntvk::DescriptorOp::DestroyBufferView, view).submit();
}
void VKAPI_CALL pnt_vkDestroyDescriptorSetLayout(VkInstance device, uint64_t layout, const void*) {
    if (!device || !layout) return;
    DescriptorQuery(device, pntvk::DescriptorOp::DestroyLayout, layout).submit();
    auto& cache = static_cast<DeviceObject*>(device)->descriptors;
    std::lock_guard guard(cache.mutex);
    cache.layouts.erase(layout);
}
void VKAPI_CALL pnt_vkDestroyDescriptorPool(VkInstance device, uint64_t pool, const void*) {
    if (!device || !pool) return;
    DescriptorQuery(device, pntvk::DescriptorOp::DestroyPool, pool).submit();
    auto& cache = static_cast<DeviceObject*>(device)->descriptors;
    std::lock_guard guard(cache.mutex);
    cache.pools.erase(pool);
}

// Addressing for both ordinary writes and update templates. Template
// records can have arbitrary byte offsets and a zero or padded stride.
struct DescriptorUpdates : DescriptorQuery {
    DeviceObject* const owner;
    CommandObject* cmd = nullptr;
    pntvk::DescriptorPush push{};

    explicit DescriptorUpdates(VkInstance device)
        : DescriptorQuery(device, pntvk::DescriptorOp::Update), owner(static_cast<DeviceObject*>(device)) {}

    DescriptorUpdates(CommandObject* obj, uint32_t bind, uint64_t layout, uint32_t set)
        : DescriptorUpdates(obj->device) {
        cmd = obj;
        push = {layout, set, bind, 0, 0};
    }

    bool flush() {
        if (!cmd && !header.count && !header.extra) return true;
        if (cmd) {
            if (status != VK_SUCCESS || header.extra) return false;
            push.count = header.count;
            const auto n = bytes.size() - sizeof(header);
            auto* out = cmd->append(pntvk::RecordOp::PushDescriptors, push, n);
            if (!out) return false;
            std::memcpy(out, bytes.data() + sizeof(header), n);
        } else if (!header.extra) {
            auto* c = get_client();
            if (status != VK_SUCCESS || !c || !c->write_descriptors(header, bytes, owner->update_failed))
                return false;
        } else if (submit() != VK_SUCCESS) return false;
        bytes.resize(sizeof(header));
        header.count = header.extra = 0;
        return true;
    }

    bool write(pntvk::DescriptorWrite w, const void* first, size_t stride, bool immutable = false) {
        using namespace pntvk;
        // An immutable sampler-only push ignores pImageInfo completely.
        // Allocation of the private set installs its immutable sampler.
        if (cmd && immutable && w.type == 0) return true;
        if (!first || !supported_descriptor(w.type) || !w.count || w.count > (cmd ? kMaxPushDescriptors : kMaxSlotsPerSet))
            return false;
        const size_t size = sizeof(w) + w.count * sizeof(DescriptorValue);
        if (size > kMaxQueryBytes - bytes.size() && !flush()) return false;
        ++header.count;
        append(w);
        for (uint32_t j = 0; j < w.count; ++j) {
            const auto* item = static_cast<const uint8_t*>(first) + j * stride;
            DescriptorValue value{};
            if (w.type <= 3 || w.type == 10) {
                using Image = VkDescriptorImageInfoAbi;
                if (w.type <= 1 && !immutable)
                    std::memcpy(&value.object, item + offsetof(Image, sampler), sizeof(value.object));
                if (w.type) {
                    std::memcpy(&value.argument, item + offsetof(Image, imageView), sizeof(value.argument));
                    uint32_t layout;
                    std::memcpy(&layout, item + offsetof(Image, imageLayout), sizeof(layout));
                    value.range = layout;
                }
            } else if (w.type <= 5) {
                std::memcpy(&value.object, item, sizeof(value.object));
            } else {
                VkDescriptorBufferInfoAbi buffer;
                std::memcpy(&buffer, item, sizeof(buffer));
                value = {buffer.buffer, buffer.offset, buffer.range};
            }
            append(value);
        }
        return status == VK_SUCCESS;
    }

    bool write(const VkWriteDescriptorSetAbi& w, const PushLayoutInfo* layout = nullptr) {
        const pntvk::DescriptorWrite item{layout ? 0 : w.dstSet, w.dstBinding, w.dstArrayElement,
                                          w.descriptorType, w.descriptorCount};
        if (item.type <= 3 || item.type == 10) {
            const bool fixed = layout && item.type <= 1 && layout->fixed(w.dstBinding);
            if (fixed && item.type == 0) return true;
            return write(item, w.pImageInfo, sizeof(VkDescriptorImageInfoAbi), fixed);
        }
        if (item.type <= 5) return write(item, w.pTexelBufferView, sizeof(uint64_t));
        return write(item, w.pBufferInfo, sizeof(VkDescriptorBufferInfoAbi));
    }
};

bool update_descriptor_sets(VkInstance device, uint32_t writeCount, const VkWriteDescriptorSetAbi* writes,
                            uint32_t copyCount, const VkCopyDescriptorSetAbi* copies) {
    using namespace pntvk;
    if ((writeCount && !writes) || (copyCount && !copies)) return false;
    DescriptorUpdates query(device);
    // Vulkan orders writes before copies, even across packet boundaries.
    for (uint32_t i = 0; i < writeCount; ++i)
        if (!query.write(writes[i])) return false;
    for (uint32_t i = 0; i < copyCount; ++i) {
        const auto& c = copies[i];
        if (sizeof(DescriptorCopy) > kMaxQueryBytes - query.bytes.size() && !query.flush()) return false;
        ++query.header.extra;
        query.append(DescriptorCopy{c.srcSet, c.dstSet, c.srcBinding, c.srcArrayElement, c.dstBinding,
                                    c.dstArrayElement, c.descriptorCount, 0});
    }
    return query.flush();
}

void VKAPI_CALL pnt_vkUpdateDescriptorSets(VkInstance device, uint32_t writeCount, const VkWriteDescriptorSetAbi* writes,
                                           uint32_t copyCount, const VkCopyDescriptorSetAbi* copies) {
    if (!device) return;
    // A void operation cannot return a transport error. Do not submit any
    // further work with stale or partially updated descriptors on this device.
    if (!update_descriptor_sets(device, writeCount, writes, copyCount, copies))
        static_cast<DeviceObject*>(device)->update_failed->store(true);
}

void VKAPI_CALL pnt_vkCmdBindDescriptorSets(VkInstance cmd, uint32_t bindPoint, uint64_t layout, uint32_t first,
                                            uint32_t count, const uint64_t* sets, uint32_t offsets,
                                            const uint32_t* dynamicOffsets) {
    using namespace pntvk;
    if (!cmd) return;
    auto* obj = static_cast<CommandObject*>(cmd);
    if (bindPoint > 1 || !layout || !count || !sets || (offsets && !dynamicOffsets) ||
        first > kMaxBoundSets || count > kMaxBoundSets - first) return obj->fail(VK_ERROR_FEATURE_NOT_PRESENT);
    const DescriptorBind req{layout, first, count, offsets, bindPoint};
    const size_t set_bytes = count * sizeof(uint64_t);
    const uint64_t offset_bytes = uint64_t(offsets) * sizeof(uint32_t);
    if (auto* out = obj->append(RecordOp::BindDescriptors, req, set_bytes + offset_bytes)) {
        std::memcpy(out, sets, set_bytes);
        if (offset_bytes) std::memcpy(out + set_bytes, dynamicOffsets, static_cast<size_t>(offset_bytes));
    }
}
