// Exercise SDL GPU's Vulkan backend, including a pitched upload and a resized swapchain.
#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdint.h>

#include "sdl3-gpu-vert.h"
#include "sdl3-gpu-frag.h"

static const Uint8 texels[4][4] = {
    {19, 70, 219, 255}, {255, 35, 64, 255}, {83, 203, 34, 255}, {16, 191, 237, 255}
};

static bool upload(SDL_GPUDevice *device, SDL_GPUTexture *image)
{
    SDL_GPUTransferBufferCreateInfo staging = {.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, .size = 64};
    SDL_GPUTransferBuffer *buffer = SDL_CreateGPUTransferBuffer(device, &staging);
    if (!buffer) return false;
    Uint8 *ptr = SDL_MapGPUTransferBuffer(device, buffer, false);
    if (!ptr) {
        SDL_ReleaseGPUTransferBuffer(device, buffer);
        return false;
    }
    SDL_memset(ptr, 0xcc, staging.size);
    SDL_memcpy(ptr + 16, texels[0], 8);
    SDL_memcpy(ptr + 32, texels[2], 8);
    SDL_UnmapGPUTransferBuffer(device, buffer);
    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(device);
    SDL_GPUCopyPass *pass = cmd ? SDL_BeginGPUCopyPass(cmd) : NULL;
    if (pass) {
        SDL_GPUTextureTransferInfo source = {.transfer_buffer = buffer, .offset = 16,
                                             .pixels_per_row = 4, .rows_per_layer = 2};
        SDL_GPUTextureRegion destination = {.texture = image, .w = 2, .h = 2, .d = 1};
        SDL_UploadToGPUTexture(pass, &source, &destination, false);
        SDL_EndGPUCopyPass(pass);
    }
    if (cmd && !pass) SDL_CancelGPUCommandBuffer(cmd);
    bool ok = pass && SDL_SubmitGPUCommandBuffer(cmd);
    SDL_ReleaseGPUTransferBuffer(device, buffer);
    return ok;
}

static bool verify(HWND window, int width, int height, unsigned frame)
{
    HDC dc = GetDC(window);
    if (!dc) return SDL_SetError("No window DC");
    const Uint64 end = SDL_GetTicks() + 1500;
    // A GPU fence alone does not guarantee the compositor has updated the window.
    int x, y;
    COLORREF pixel, expected;
    do {
        for (int i = 0; i <= 4; ++i) {
            x = i == 4 ? 2 : (1 + 2 * (i & 1)) * width / 4;
            y = i == 4 ? 2 : (1 + (i & 2)) * height / 4;
            if (i < 4) {
                const Uint8 *t = texels[i];
                expected = frame % 2 ? RGB(t[2], t[1], t[0]) : RGB(t[0], t[1], t[2]);
            } else {
                expected = RGB(0, 0, 255);
            }
            pixel = GetPixel(dc, x, y);
            if (pixel != expected) break;
        }
        if (pixel == expected) {
            ReleaseDC(window, dc);
            return true;
        }
        SDL_Delay(4);
    } while (SDL_GetTicks() < end);
    ReleaseDC(window, dc);
    return SDL_SetError("Frame %u at %d,%d got %06lx, expected %06lx", frame, x, y, pixel, expected);
}

static bool draw(SDL_Window *window, SDL_GPUDevice *device, SDL_GPUGraphicsPipeline *pipeline,
                 SDL_GPUTextureSamplerBinding binding)
{
    HWND hwnd = SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
    if (!hwnd) return SDL_SetError("Missing HWND");
    Uint32 old_width = 0;
    for (unsigned frame = 0; frame < 8; ++frame) {
        if (frame == 4 && (!SDL_SetWindowSize(window, 631, 343) || !SDL_SyncWindow(window))) return false;
        SDL_PumpEvents();
        SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(device);
        if (!cmd) return false;
        SDL_GPUTexture *target = NULL;
        Uint32 w = 0, h = 0;
        if (!SDL_WaitAndAcquireGPUSwapchainTexture(cmd, window, &target, &w, &h) || !target) {
            SDL_CancelGPUCommandBuffer(cmd);
            return SDL_SetError("No visible swapchain image for frame %u", frame);
        }
        const SDL_GPUColorTargetInfo color = {
            .texture = target, .clear_color = {0, 0, 1, 1},
            .load_op = SDL_GPU_LOADOP_CLEAR, .store_op = SDL_GPU_STOREOP_STORE
        };
        const float settings[4] = {1.0f / w, 1.0f / h, (float)(frame % 2), 0};
        SDL_PushGPUFragmentUniformData(cmd, 0, settings, sizeof(settings));
        SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(cmd, &color, 1, NULL);
        if (!pass) {
            SDL_SubmitGPUCommandBuffer(cmd);
            return false;
        }
        const SDL_Rect rect = {8, 8, (int)w - 16, (int)h - 16};
        SDL_SetGPUScissor(pass, &rect);
        SDL_BindGPUGraphicsPipeline(pass, pipeline);
        SDL_BindGPUFragmentSamplers(pass, 0, &binding, 1);
        SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
        SDL_EndGPURenderPass(pass);
        SDL_GPUFence *fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
        if (!fence) return false;
        bool ok = SDL_WaitForGPUFences(device, true, &fence, 1) && SDL_QueryGPUFence(device, fence);
        SDL_ReleaseGPUFence(device, fence);
        if (!ok || !verify(hwnd, w, h, frame)) return false;
        if (frame == 4 && w <= old_width) return SDL_SetError("Swapchain did not resize");
        printf("SDL_GPU frame %u %ux%u passed\n", frame, w, h);
        old_width = w;
    }
    return true;
}

static SDL_GPUShader *shader(SDL_GPUDevice *device, const uint32_t *code, size_t length, SDL_GPUShaderStage stage)
{
    SDL_GPUShaderCreateInfo info = {
        .code_size = length, .code = (const Uint8 *)code, .entrypoint = "main",
        .format = SDL_GPU_SHADERFORMAT_SPIRV, .stage = stage,
        .num_samplers = stage == SDL_GPU_SHADERSTAGE_FRAGMENT,
        .num_uniform_buffers = stage == SDL_GPU_SHADERSTAGE_FRAGMENT
    };
    return SDL_CreateGPUShader(device, &info);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    SDL_SetMainReady();
    bool ok = false, claimed = false;
    const char *step = "initialize";
    SDL_Window *window = NULL;
    SDL_GPUDevice *device = NULL;
    SDL_GPUShader *vs = NULL, *fs = NULL;
    SDL_GPUGraphicsPipeline *pipeline = NULL;
    SDL_GPUTextureSamplerBinding binding = {0};
    if (!SDL_Init(SDL_INIT_VIDEO)) goto done;
    step = "Vulkan device";
    device = SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_SPIRV, false, "vulkan");
    if (!device) goto done;
    printf("SDL_GPU driver=%s\n", SDL_GetGPUDeviceDriver(device));
    step = "window";
    window = SDL_CreateWindow("ParallelWin SDL GPU", 441, 289, SDL_WINDOW_RESIZABLE);
    if (!window || !(claimed = SDL_ClaimWindowForGPUDevice(device, window))) goto done;
    step = "shaders";
    vs = shader(device, vert, sizeof(vert), SDL_GPU_SHADERSTAGE_VERTEX);
    fs = shader(device, frag, sizeof(frag), SDL_GPU_SHADERSTAGE_FRAGMENT);
    if (!vs || !fs) goto done;
    const SDL_GPUColorTargetDescription color = {.format = SDL_GetGPUSwapchainTextureFormat(device, window)};
    const SDL_GPUGraphicsPipelineCreateInfo state = {
        .vertex_shader = vs, .fragment_shader = fs, .primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST,
        .target_info = {.num_color_targets = 1, .color_target_descriptions = &color}
    };
    step = "pipeline";
    pipeline = SDL_CreateGPUGraphicsPipeline(device, &state);
    if (!pipeline) goto done;
    step = "texture";
    const SDL_GPUTextureCreateInfo image = {
        .type = SDL_GPU_TEXTURETYPE_2D, .format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
        .usage = SDL_GPU_TEXTUREUSAGE_SAMPLER, .width = 2, .height = 2, .layer_count_or_depth = 1, .num_levels = 1
    };
    const SDL_GPUSamplerCreateInfo sampler = {.min_filter = SDL_GPU_FILTER_NEAREST, .mag_filter = SDL_GPU_FILTER_NEAREST};
    binding.texture = SDL_CreateGPUTexture(device, &image);
    binding.sampler = SDL_CreateGPUSampler(device, &sampler);
    if (!binding.texture || !binding.sampler || !upload(device, binding.texture)) goto done;
    step = "drawing";
    ok = draw(window, device, pipeline, binding);
done:
    if (!ok) printf("SDL_GPU FAIL at %s: %s\n", step, SDL_GetError());
    if (device) SDL_WaitForGPUIdle(device);
    if (binding.sampler) SDL_ReleaseGPUSampler(device, binding.sampler);
    if (binding.texture) SDL_ReleaseGPUTexture(device, binding.texture);
    if (pipeline) SDL_ReleaseGPUGraphicsPipeline(device, pipeline);
    if (vs) SDL_ReleaseGPUShader(device, vs);
    if (fs) SDL_ReleaseGPUShader(device, fs);
    if (claimed) SDL_ReleaseWindowFromGPUDevice(device, window);
    if (window) SDL_DestroyWindow(window);
    if (device) SDL_DestroyGPUDevice(device);
    SDL_Quit();
    if (ok) puts("SDL_GPU_OK");
    return !ok;
}
