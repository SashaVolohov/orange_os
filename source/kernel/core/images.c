#include "core.h"

#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR

#define STBI_MALLOC(sz)           kmalloc(sz)
#define STBI_REALLOC(p, newsz)    krealloc(p, newsz)
#define STBI_FREE(p)              kfree(p)

#define STBI_ASSERT(x)            ((void)(x))

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

uint8_t* decode_image_to_bmp(const uint8_t* raw_data, size_t raw_size, size_t* out_bmp_size) {
    int w = 0, h = 0, channels = 0;
    uint8_t* rgba = stbi_load_from_memory(raw_data, (int)raw_size, &w, &h, &channels, 4);
    if (!rgba || w <= 0 || h <= 0) {
        return NULL;
    }

    size_t pixel_bytes = (size_t)w * (size_t)h * 4;
    size_t total_size = 54 + pixel_bytes;
    uint8_t* bmp = (uint8_t*)kmalloc(total_size + 2048);
    if (!bmp) {
        stbi_image_free(rgba);
        return NULL;
    }

    memset(bmp, 0, 54);

    bmp[0] = 'B';
    bmp[1] = 'M';
    *(uint32_t*)(bmp + 2)  = (uint32_t)total_size;
    *(uint32_t*)(bmp + 10) = 54;

    *(uint32_t*)(bmp + 14) = 40;
    *(int32_t*)(bmp + 18)  = w;
    *(int32_t*)(bmp + 22)  = -h;
    *(uint16_t*)(bmp + 26) = 1;
    *(uint16_t*)(bmp + 28) = 32;
    *(uint32_t*)(bmp + 34) = (uint32_t)pixel_bytes;

    uint8_t* dst = bmp + 54;
    size_t total_pixels = (size_t)w * (size_t)h;
    for (size_t i = 0; i < total_pixels; i++) {
        dst[i * 4 + 0] = rgba[i * 4 + 2]; // B
        dst[i * 4 + 1] = rgba[i * 4 + 1]; // G
        dst[i * 4 + 2] = rgba[i * 4 + 0]; // R
        dst[i * 4 + 3] = rgba[i * 4 + 3]; // A
    }

    stbi_image_free(rgba);
    *out_bmp_size = total_size;
    return bmp;
}