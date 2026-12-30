// Point-sampled tiles across both seams, interleaved with an ordinary
// texture on the same pipeline. Exercise full and partial GPU uploads.
#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REQUIRE(expr)                                                                                          \
    do {                                                                                                       \
        if (!(expr)) {                                                                                         \
            printf("SDL_ATLAS FAIL line=%u %s: %s\n", __LINE__, #expr, SDL_GetError());                        \
            goto done;                                                                                         \
        }                                                                                                      \
    } while (0)

enum { tile = 32, count = 3, bands = 5 };
static const int widths[count] = {512, 16384, 80};
static const int heights[count] = {14272, 32, 64};
static SDL_Color texel(int image, int frame, int x, int y)
{
    return (SDL_Color){(Uint8)(x * 17 + y / 32), (Uint8)(y * 41 + x / 32),
                       (Uint8)(40 + image * 60 + frame * 19), 255};
}
static SDL_Rect region(int image, int band)
{
    int w = widths[image], h = heights[image];
    switch (band) {
    case 0:
        return (SDL_Rect){0, 0, tile, tile};
    case 1:
        return (SDL_Rect){w / 2 - tile / 2, h / 2 - tile / 2, tile, tile};
    case 2:
        return (SDL_Rect){w - tile, h - tile, tile, tile};
    case 3:
        return (SDL_Rect){w - tile, 0, tile, tile};
    default:
        return (SDL_Rect){0, h - tile, tile, tile};
    }
}
int main(void)
{
    SDL_Window *window = NULL;
    SDL_Renderer *renderer = NULL;
    SDL_Texture *textures[count] = {0};
    SDL_Color *pixels = NULL;
    SDL_Surface *image = NULL;
    int result = 1;
    setvbuf(stdout, NULL, _IONBF, 0);
    SDL_SetMainReady();
    REQUIRE(SDL_Init(SDL_INIT_VIDEO));
    window = SDL_CreateWindow("SDL3 large texture", 384, 216, 0);
    REQUIRE(window);
    renderer = SDL_CreateRenderer(window, "direct3d12");
    REQUIRE(renderer && !strcmp(SDL_GetRendererName(renderer), "direct3d12"));
    for (int frame = 0; frame < 2; ++frame) {
        for (int i = 0; i < count; ++i) {
            SDL_Rect r = frame ? region(i, 1) : (SDL_Rect){0, 0, widths[i], heights[i]};
            if (!frame) {
                textures[i] =
                    SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, r.w, r.h);
                REQUIRE(textures[i]);
                REQUIRE(SDL_SetTextureScaleMode(textures[i], SDL_SCALEMODE_NEAREST));
                REQUIRE(SDL_SetTextureBlendMode(textures[i], SDL_BLENDMODE_NONE));
            }
            pixels = malloc(r.w * r.h * sizeof(*pixels));
            REQUIRE(pixels);
            for (int y = 0; y < r.h; ++y)
                for (int x = 0; x < r.w; ++x)
                    pixels[y * r.w + x] = texel(i, frame, r.x + x, r.y + y);
            REQUIRE(SDL_UpdateTexture(textures[i], &r, pixels, r.w * sizeof(*pixels)));
            free(pixels);
            pixels = NULL;
        }
        REQUIRE(SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255));
        REQUIRE(SDL_RenderClear(renderer));
        for (int b = 0; b < bands; ++b)
            for (int i = 0; i < count; ++i) {
                SDL_Rect r = region(i, b);
                SDL_FRect src = {(float)r.x, (float)r.y, tile, tile};
                SDL_FRect dst = {(float)(i * tile), (float)(b * tile), tile, tile};
                REQUIRE(SDL_RenderTexture(renderer, textures[i], &src, &dst));
            }
        image = SDL_RenderReadPixels(renderer, NULL);
        REQUIRE(image);
        unsigned errors = 0;
        for (int b = 0; b < bands; ++b)
            for (int i = 0; i < count; ++i) {
                SDL_Rect r = region(i, b), update = region(i, 1);
                int bad = 0;
                for (int y = 0; y < tile; ++y)
                    for (int x = 0; x < tile; ++x) {
                        SDL_Point p = {x + r.x, y + r.y};
                        SDL_Color expected = texel(i, frame && SDL_PointInRect(&p, &update), p.x, p.y), got;
                        REQUIRE(SDL_ReadSurfacePixel(image, i * tile + x, b * tile + y, &got.r, &got.g, &got.b,
                                                     &got.a));
                        if (memcmp(&expected, &got, sizeof(got))) {
                            if (!bad++)
                                printf("image=%d region=%d uv=%d,%d expect=%u,%u,%u got=%u,%u,%u\n", i, b, p.x,
                                       p.y, expected.r, expected.g, expected.b, got.r, got.g, got.b);
                            ++errors;
                        }
                    }
            }
        printf("frame=%d pixels=%u errors=%u\n", frame, count * bands * tile * tile, errors);
        REQUIRE(!errors);
        SDL_DestroySurface(image);
        image = NULL;
        REQUIRE(SDL_RenderPresent(renderer));
    }
    puts("SDL_ATLAS_OK");
    result = 0;
done:
    free(pixels);
    if (image)
        SDL_DestroySurface(image);
    for (int i = 0; i < count; ++i)
        if (textures[i])
            SDL_DestroyTexture(textures[i]);
    if (renderer)
        SDL_DestroyRenderer(renderer);
    if (window)
        SDL_DestroyWindow(window);
    SDL_Quit();
    return result;
}
