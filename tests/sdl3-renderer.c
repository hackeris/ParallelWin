// Exercise SDL's shipped Direct3D 11 or OpenGL backend through its public API.
#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <SDL3/SDL_opengl.h>

#include <stdio.h>
#include <string.h>

struct Color { Uint8 red, green, blue, alpha; };
static const struct Color blue = {20, 72, 192, 255};
static const struct Color green = {32, 224, 76, 255};
static const struct Color background = {72, 41, 27, 255};

static bool write_texture(SDL_Texture *texture, const SDL_Rect *rect, struct Color color)
{
    void *pixels = NULL;
    int pitch = 0;
    if (!SDL_LockTexture(texture, rect, &pixels, &pitch)) return false;
    for (int y = 0; y < rect->h; ++y) {
        Uint8 *row = (Uint8 *)pixels + y * pitch;
        for (int x = 0; x < rect->w; ++x) memcpy(row + x * 4, &color, 4);
    }
    SDL_UnlockTexture(texture);
    return true;
}

static bool color_at(SDL_Surface *surface, int x, int y, struct Color expected)
{
    struct Color actual;
    if (!SDL_ReadSurfacePixel(surface, x, y, &actual.red, &actual.green, &actual.blue, &actual.alpha)) return false;
    if (memcmp(&actual, &expected, sizeof actual) == 0) return true;
    printf("SDL_RENDERER at (%d,%d) was (%u,%u,%u,%u), expected (%u,%u,%u,%u)\n", x, y,
           actual.red, actual.green, actual.blue, actual.alpha,
           expected.red, expected.green, expected.blue, expected.alpha);
    return false;
}

static bool expect_target(SDL_Renderer *renderer, int width, int height, const SDL_FRect *texture_rect, float scale)
{
    SDL_Surface *image = SDL_RenderReadPixels(renderer, NULL);
    if (!image) return false;
    int x = (int)texture_rect->x, y = (int)texture_rect->y;
    bool matches = image->w == width && image->h == height && color_at(image, 0, 0, background) &&
        color_at(image, x + (int)scale, y + (int)scale, blue) &&
        color_at(image, x + (int)(6 * scale), y + (int)(3 * scale), green) &&
        color_at(image, x + (int)(12 * scale), y + (int)(6 * scale), blue);
    SDL_DestroySurface(image);
    return matches;
}

static bool paint(SDL_Renderer *renderer, SDL_Texture *texture, const SDL_FRect *dest)
{
    return SDL_SetRenderDrawColor(renderer, background.red, background.green, background.blue, background.alpha) &&
        SDL_RenderClear(renderer) && SDL_RenderTexture(renderer, texture, NULL, dest);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    SDL_SetMainReady();
    SDL_Window *window = NULL;
    SDL_Renderer *renderer = NULL;
    SDL_Texture *stream = NULL;
    SDL_Texture *target = NULL;
    int status = 1;
    const char *step = "initialize";
    const char *driver = argc > 1 ? argv[1] : "direct3d11";
    if (!SDL_Init(SDL_INIT_VIDEO)) goto done;
    window = SDL_CreateWindow("ParallelWin SDL 3", 512, 320, SDL_WINDOW_RESIZABLE);
    step = "create renderer";
    if (!window || !(renderer = SDL_CreateRenderer(window, driver))) goto done;
    printf("SDL_RENDERER %s\n", SDL_GetRendererName(renderer));
    if (!strcmp(driver, "opengl")) {
        // GLAPIENTRY keeps the Win32 stack balanced across OpenGL calls.
        typedef const GLubyte *(GLAPIENTRYP GetStringProc)(GLenum);
        GetStringProc get_string = (GetStringProc)SDL_GL_GetProcAddress("glGetString");
        const GLubyte *renderer_name = get_string ? get_string(GL_RENDERER) : NULL;
        if (renderer_name) printf("SDL_RENDERER GL_RENDERER %s\n", (const char *)renderer_name);
    }

    step = "stream RGBA";
    const SDL_Rect whole = {0, 0, 13, 7}, patch = {3, 2, 7, 3};
    stream = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, whole.w, whole.h);
    if (!stream || !SDL_SetTextureScaleMode(stream, SDL_SCALEMODE_NEAREST) ||
        !write_texture(stream, &whole, blue) || !write_texture(stream, &patch, green)) goto done;

    step = "draw and read BGRA target";
    target = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_BGRA32, SDL_TEXTUREACCESS_TARGET, 27, 19);
    const SDL_FRect unscaled = {4, 5, 13, 7};
    if (!target || !SDL_SetRenderTarget(renderer, target) || !paint(renderer, stream, &unscaled) ||
        !expect_target(renderer, 27, 19, &unscaled, 1) || !SDL_SetRenderTarget(renderer, NULL)) goto done;
    puts("SDL_RENDERER offscreen cropped streaming update passed");

    step = "window readback and presentation";
    const SDL_FRect scaled = {64, 56, 260, 140};
    int width = 0, height = 0;
    if (!SDL_GetRenderOutputSize(renderer, &width, &height) || !paint(renderer, stream, &scaled) ||
        !expect_target(renderer, width, height, &scaled, 20) || !SDL_RenderPresent(renderer)) goto done;
    puts("SDL_RENDERER window readback and presentation passed");

    step = "resize and redraw";
    const int old_width = width;
    if (!SDL_SetWindowSize(window, 644, 392) || !SDL_SyncWindow(window)) goto done;
    SDL_PumpEvents();
    if (!SDL_GetRenderOutputSize(renderer, &width, &height) || width <= old_width ||
        !paint(renderer, stream, &scaled) || !expect_target(renderer, width, height, &scaled, 20) ||
        !SDL_RenderPresent(renderer)) goto done;
    printf("SDL_RENDERER resized and presented %dx%d\n", width, height);
    puts("SDL_RENDERER_OK");
    status = 0;

    const Uint64 deadline = SDL_GetTicks() + 12000;
    while (SDL_GetTicks() < deadline) {
        SDL_Event event;
        if (SDL_WaitEventTimeout(&event, 100) && event.type == SDL_EVENT_QUIT) break;
    }

done:
    if (status) printf("SDL_RENDERER FAIL at %s: %s\n", step, SDL_GetError());
    if (target) SDL_DestroyTexture(target);
    if (stream) SDL_DestroyTexture(stream);
    if (renderer) SDL_DestroyRenderer(renderer);
    if (window) SDL_DestroyWindow(window);
    SDL_Quit();
    return status;
}
