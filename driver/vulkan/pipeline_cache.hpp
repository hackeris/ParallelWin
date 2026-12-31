// Native pipeline cache objects and short-lived fd transfers. Cache contents
// belong to the application. No cache files or process-global profile here.
class PipelineObjects {
    struct Blob {
        u64 device = 0, size = 0;
        int fd = -1;
        u8* data = nullptr;
        bool download = false;

        ~Blob() {
            if (data) ::munmap(data, blob_size(size));
            if (fd >= 0) ::close(fd);
        }

        bool create(u64 owner, u64 count, bool readback) {
            const auto bytes = blob_size(count);
            if (!bytes || bytes > SIZE_MAX) return false;
            fd = static_cast<int>(syscall(SYS_memfd_create, "pntvk-pipeline", MFD_CLOEXEC));
            if (fd < 0 || ::ftruncate(fd, static_cast<off_t>(bytes)) != 0) return false;
            void* ptr = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            if (ptr == MAP_FAILED) return false;
            device = owner;
            size = count;
            data = static_cast<u8*>(ptr);
            download = readback;
            return true;
        }
    };

    struct Cache {
        u64 owner = 0;
        VkDevice device = VK_NULL_HANDLE;
        VkPipelineCache object = VK_NULL_HANDLE;
    };

    HandleTable<Cache> caches;
    std::unordered_map<u32, std::unique_ptr<Blob>> transfers;
    u32 next = 1;

    u32 stage(std::unique_ptr<Blob> blob) {
        u32 token;
        do {
            token = kMappedAllocation | kStagedBlob | (next++ & (kStagedBlob - 1));
        } while (transfers.contains(token));
        transfers.emplace(token, std::move(blob));
        return token;
    }

    static bool compatible(const VkPhysicalDeviceProperties& props, const u8* data, u64 size) {
        VkPipelineCacheHeaderVersionOne header{};
        if (size < sizeof(header)) return false;
        std::memcpy(&header, data, sizeof(header));
        return header.headerSize >= sizeof(header) && header.headerSize <= size &&
               header.headerVersion == VK_PIPELINE_CACHE_HEADER_VERSION_ONE && header.vendorID == props.vendorID &&
               header.deviceID == props.deviceID && !std::memcmp(header.pipelineCacheUUID, props.pipelineCacheUUID, VK_UUID_SIZE);
    }

    VkResult read_cache(VkDevice device, VkPipelineCache cache, const PipelineReq& req,
                        PipelineReply& reply, std::vector<u8>& out) {
        size_t size = 0;
        if (req.op == PipelineOp::CacheSize || req.size > kInlineOutput) {
            const auto rc = vkGetPipelineCacheData(device, cache, &size, nullptr);
            if (rc != VK_SUCCESS) return rc;
            if (req.op == PipelineOp::CacheSize) {
                reply.value = size;
                return VK_SUCCESS;
            }
            size = std::min<u64>(size, req.size);
        } else {
            size = static_cast<size_t>(req.size);
        }
        const auto capacity = size;
        std::unique_ptr<Blob> blob;
        u8* data;
        if (size > kInlineOutput) {
            blob = std::make_unique<Blob>();
            if (!blob->create(req.device, size, true)) return VK_ERROR_OUT_OF_HOST_MEMORY;
            data = blob->data;
        } else {
            // A non-null zero-capacity destination is not a size query.
            out.resize(sizeof(reply) + std::max<size_t>(size, 1));
            data = out.data() + sizeof(reply);
        }
        // The native driver decides how many complete entries fit and how
        // to encode a valid, truncated cache. Never slice opaque cache data.
        auto rc = vkGetPipelineCacheData(device, cache, &size, data);
        if (rc != VK_SUCCESS && rc != VK_INCOMPLETE) return rc;
        if (size > capacity) return VK_ERROR_INITIALIZATION_FAILED;
        reply.value = size;
        if (blob && size) reply.token = stage(std::move(blob));
        return rc;
    }

public:
    VkPipelineCache get(u64 owner, u64 id) {
        auto cache = caches.get(id);
        return cache && cache->owner == owner ? cache->object : VK_NULL_HANDLE;
    }

    void destroy_device(u64 device) {
        std::erase_if(transfers, [=](const auto& e) { return e.second->device == device; });
        for (auto& c : caches.take_if([=](const auto& e) { return e.owner == device; }))
            vkDestroyPipelineCache(c->device, c->object, nullptr);
    }

    bool export_blob(u32 token, u64 bytes, u32& id, int& fd) {
        auto it = transfers.find(token);
        if (it == transfers.end() || it->second->fd < 0 || !bytes || bytes > blob_size(it->second->size)) return false;
        auto& blob = *it->second;
        id = token;
        fd = blob.fd;
        blob.fd = -1;
        if (blob.download) transfers.erase(it);
        return true;
    }

    template<class Host>
    VkResult shader(Host& host, LogicalDeviceState& dev, u64 owner, const u8* data, u64 size, u64& object) {
        if (size < 20 || (size & 3) || size > SIZE_MAX) return VK_ERROR_INITIALIZATION_FAILED;
        u32 magic = 0;
        std::memcpy(&magic, data, sizeof(magic));
        if (magic != 0x07230203u) return VK_ERROR_INITIALIZATION_FAILED;
        VkShaderModuleCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        ci.codeSize = size;
        ci.pCode = reinterpret_cast<const u32*>(data);
        auto st = std::make_shared<ShaderModuleState>();
        st->owner_device = owner;
        st->device = dev.device;
        draw_parameters::Rewrite shader;
        if (dev.draw_offset) {
            if (!shader.run(ci.pCode, ci.codeSize / sizeof(u32), dev.draw_offset)) return VK_ERROR_FEATURE_NOT_PRESENT;
            if (!shader.code.empty()) {
                ci.codeSize = shader.code.size() * sizeof(u32);
                ci.pCode = shader.code.data();
                st->draw_parameters = true;
            }
        }
        std::vector<u32> cube;
        if (maleoon_916(dev.physical->props)) {
            if (!cube_reference::rewrite(ci.pCode, ci.codeSize / sizeof(u32), cube)) return VK_ERROR_FEATURE_NOT_PRESENT;
            if (!cube.empty()) {
                ci.pCode = cube.data();
                ci.codeSize = cube.size() * sizeof(u32);
            }
        }
        if (dev.physical->props.vendorID == 0x19e5) {
            if (!cube_array::inspect(ci.pCode, ci.codeSize / sizeof(u32),
                                     dev.physical->shadow && dev.enabled.imageCubeArray, st->deferred))
                return VK_ERROR_FEATURE_NOT_PRESENT;
            if (!st->deferred.empty()) {
                object = host.shaders.insert(st);
                return object ? VK_SUCCESS : VK_ERROR_OUT_OF_HOST_MEMORY;
            }
        }
        const VkResult rc = vkCreateShaderModule(dev.device, &ci, nullptr, &st->module);
        if (rc == VK_SUCCESS) object = host.shaders.insert(st);
        return rc;
    }

    template<class Host>
    VkResult execute(Host& host, const PipelineReq& req, RecordReader r, PipelineReply& reply, std::vector<u8>& out) {
        auto dev = host.devices.get(req.device);
        if (!dev) return VK_ERROR_INITIALIZATION_FAILED;
        if (req.op == PipelineOp::Stage) {
            if (req.token || r.left || req.size <= kInlineInput) return VK_ERROR_INITIALIZATION_FAILED;
            auto blob = std::make_unique<Blob>();
            if (!blob->create(req.device, req.size, false)) return VK_ERROR_OUT_OF_HOST_MEMORY;
            reply.token = stage(std::move(blob));
            return VK_SUCCESS;
        }
        if (req.op == PipelineOp::Cancel) {
            auto it = transfers.find(req.token);
            if (it != transfers.end() && it->second->device == req.device) transfers.erase(it);
            return VK_SUCCESS;
        }
        std::unique_ptr<Blob> blob;
        const auto* data = r.data;
        if (req.token) {
            auto it = transfers.find(req.token);
            if (r.left || it == transfers.end() || it->second->device != req.device || it->second->size != req.size ||
                it->second->download || it->second->fd >= 0) return VK_ERROR_INITIALIZATION_FAILED;
            blob = std::move(it->second);
            transfers.erase(it);
            data = blob->data;
        } else if (req.op != PipelineOp::CacheData && r.left != req.size) {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        if (req.op == PipelineOp::CreateShader) return shader(host, *dev, req.device, data, req.size, reply.value);
        if (req.op == PipelineOp::CreateCache) {
            VkPipelineCacheCreateInfo ci{};
            ci.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
            if (compatible(dev->physical->props, data, req.size)) {
                ci.initialDataSize = req.size;
                ci.pInitialData = data;
            }
            auto cache = std::make_shared<Cache>();
            cache->owner = req.device;
            cache->device = dev->device;
            const auto rc = vkCreatePipelineCache(dev->device, &ci, nullptr, &cache->object);
            if (rc == VK_SUCCESS) reply.value = caches.insert(cache);
            return rc;
        }
        auto cache = get(req.device, req.object);
        if (!cache) return VK_ERROR_INITIALIZATION_FAILED;
        if (req.op == PipelineOp::DestroyCache) {
            caches.erase(req.object);
            vkDestroyPipelineCache(dev->device, cache, nullptr);
            return VK_SUCCESS;
        }
        if (req.op == PipelineOp::MergeCaches) {
            if (!req.size || req.size % sizeof(u64)) return VK_ERROR_INITIALIZATION_FAILED;
            const size_t n = req.size / sizeof(u64);
            auto sources = std::unique_ptr<VkPipelineCache[]>(new (std::nothrow) VkPipelineCache[n]);
            if (!sources) return VK_ERROR_OUT_OF_HOST_MEMORY;
            for (size_t i = 0; i < n; ++i) {
                u64 handle = 0;
                std::memcpy(&handle, data + i * sizeof(handle), sizeof(handle));
                if (handle == req.object || !(sources[i] = get(req.device, handle))) return VK_ERROR_INITIALIZATION_FAILED;
            }
            return vkMergePipelineCaches(dev->device, cache, u32(n), sources.get());
        }
        if (req.op == PipelineOp::CacheSize || req.op == PipelineOp::CacheData)
            return read_cache(dev->device, cache, req, reply, out);
        return VK_ERROR_INITIALIZATION_FAILED;
    }

    template<class Host>
    i32 control(Host& host, RecordReader r, std::vector<u8>& out) {
        PipelineReq req{};
        if (!r.take(req)) return -1;
        PipelineReply reply{};
        reply.result = execute(host, req, r, reply, out);
        const bool bytes = req.op == PipelineOp::CacheData && !reply.token &&
                           (reply.result == VK_SUCCESS || reply.result == VK_INCOMPLETE);
        out.resize(sizeof(reply) + (bytes ? reply.value : 0));
        std::memcpy(out.data(), &reply, sizeof(reply));
        return 0;
    }
};
