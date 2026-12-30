// Public SDL3 API only. Force a real transfer from one render target to the
// next, with alternating textures, dynamic scissor boxes and point/line draws.
#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <stdio.h>
#include <string.h>

#define REQUIRE(expr) do { if (!(expr)) { printf("SDL_SPRITES FAIL line=%u %s: %s\n", \
                                  __LINE__, #expr, SDL_GetError()); goto done; } } while (0)

static const SDL_Color ink[] = {{236, 104, 44, 255}, {42, 183, 211, 255}};
static const SDL_Color paper = {33, 46, 59, 255};
static const SDL_Color pen = {184, 220, 16, 255};

static bool color_at(SDL_Surface *image, int x, int y, SDL_Color expected)
{
    SDL_Color c;
    if (!SDL_ReadSurfacePixel(image, x, y, &c.r, &c.g, &c.b, &c.a)) return false;
    if (!memcmp(&c, &expected, sizeof(c))) return true;
    printf("(%d,%d) got %u %u %u %u expected %u %u %u %u\n",
           x, y, c.r, c.g, c.b, c.a, expected.r, expected.g, expected.b, expected.a);
    return false;
}
int main(int argc, char **argv)
{
    enum { width = 384, height = 216, columns = 32, rows = 16 };
    SDL_Window *window = NULL;
    SDL_Renderer *renderer = NULL;
    SDL_Texture *tiles[2] = {NULL, NULL};
    SDL_Texture *layer = NULL;
    SDL_Surface *image = NULL;
    int result = 1;
    setvbuf(stdout, NULL, _IONBF, 0);
    SDL_SetMainReady();
    const char *backend = argc >= 2 ? argv[1] : "direct3d12";
    REQUIRE(SDL_Init(SDL_INIT_VIDEO));
    window = SDL_CreateWindow("SDL3 sprites", width, height, 0);
    REQUIRE(window != NULL);
    renderer = SDL_CreateRenderer(window, backend);
    REQUIRE(renderer && !strcmp(SDL_GetRendererName(renderer), backend));
    printf("SDL_SPRITES backend=%s\n", SDL_GetRendererName(renderer));
    for (int i = 0; i < 2; ++i) {
        tiles[i] = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, 1, 1);
        REQUIRE(tiles[i] != NULL);
        REQUIRE(SDL_SetTextureScaleMode(tiles[i], SDL_SCALEMODE_NEAREST));
        REQUIRE(SDL_UpdateTexture(tiles[i], NULL, &ink[i], sizeof(ink[i])));
    }
    layer = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_BGRA32, SDL_TEXTUREACCESS_TARGET, width, height);
    REQUIRE(layer != NULL);
    REQUIRE(SDL_SetTextureScaleMode(layer, SDL_SCALEMODE_NEAREST));
    REQUIRE(SDL_SetTextureBlendMode(layer, SDL_BLENDMODE_NONE));
    const int counts[] = {8, 96, columns * rows, columns * rows};
    for (unsigned frame = 0; frame < sizeof(counts) / sizeof(*counts); ++frame) {
        const int n = counts[frame];
        const int phase = frame & 1;
        printf("SDL_SPRITES frame=%u sprites=%d\n", frame, n);
        Uint64 start = SDL_GetTicksNS();
        REQUIRE(SDL_SetRenderTarget(renderer, layer));
        REQUIRE(SDL_SetRenderDrawColor(renderer, paper.r, paper.g, paper.b, paper.a));
        REQUIRE(SDL_RenderClear(renderer));
        for (int i = 0; i < n; ++i) {
            const int x = i % columns * 12, y = i / columns * 12;
            const SDL_Rect clip = {x + 1, y + 2, 10, 8};
            const SDL_FRect dest = {(float)x, (float)y, 12, 12};
            REQUIRE(SDL_SetRenderClipRect(renderer, &clip));
            REQUIRE(SDL_RenderTexture(renderer, tiles[(i + phase) & 1], NULL, &dest));
        }
        REQUIRE(SDL_SetRenderClipRect(renderer, NULL));
        REQUIRE(SDL_SetRenderDrawColor(renderer, pen.r, pen.g, pen.b, pen.a));
        REQUIRE(SDL_RenderPoint(renderer, 15, 200));
        REQUIRE(SDL_RenderLine(renderer, 21, 204, 278, 204));
        REQUIRE(SDL_SetRenderTarget(renderer, NULL));
        REQUIRE(SDL_RenderTexture(renderer, layer, NULL, NULL));
        image = SDL_RenderReadPixels(renderer, NULL);
        REQUIRE(image && image->w == width && image->h == height);
        Uint64 render_us = (SDL_GetTicksNS() - start) / 1000;
        for (int i = 0; i < columns * rows; ++i) {
            const int x = i % columns * 12, y = i / columns * 12;
            REQUIRE(color_at(image, x + 4, y + 6, i < n ? ink[(i + phase) & 1] : paper));
            REQUIRE(color_at(image, x, y + 6, paper));
            REQUIRE(color_at(image, x + 8, y + 10, paper));
        }
        REQUIRE(color_at(image, 15, 200, pen) && color_at(image, 16, 200, paper));
        REQUIRE(color_at(image, 92, 204, pen) && color_at(image, 92, 205, paper));
        SDL_DestroySurface(image);
        image = NULL;
        REQUIRE(SDL_RenderPresent(renderer));
        printf("SDL_SPRITES frame=%u samples=%u errors=0 draw_read_us=%llu\n", frame,
               3 * columns * rows + 4, (unsigned long long)render_us);
        SDL_PumpEvents();
    }
    puts("SDL_SPRITES_OK");
    result = 0;
done:
    if (image) SDL_DestroySurface(image);
    if (layer) SDL_DestroyTexture(layer);
    for (int i = 0; i < 2; ++i) if (tiles[i]) SDL_DestroyTexture(tiles[i]);
    if (renderer) SDL_DestroyRenderer(renderer);
    if (window) SDL_DestroyWindow(window);
    SDL_Quit();
    return result;
}
