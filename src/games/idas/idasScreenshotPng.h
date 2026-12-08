#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>


typedef enum
{
    IDAS_PNG_AS_IS = 0,
    IDAS_PNG_ROTATE_90,     
    IDAS_PNG_ROTATE_180,
    IDAS_PNG_ROTATE_270,    

    IDAS_PNG_BOTTOM_UP = 0x100
} IDAS_PngOrientation;

typedef enum
{
    IDAS_PNG_RGB = 0,
    IDAS_PNG_BGR
} IDAS_PngColours;


uint8_t *idasPngEncode(const uint8_t *pixels, uint32_t width, uint32_t height,
                       IDAS_PngOrientation orientation, IDAS_PngColours colours, int level,
                       void *(*alloc)(size_t size),
                       uint32_t *outWidth, uint32_t *outHeight, uint32_t *outSize);

uint8_t *idasImageResampleBgra(const uint8_t *pixels, uint32_t width, uint32_t height,
                               uint32_t bytesPerPixel, uint32_t dstWidth, uint32_t dstHeight,
                               int topFirst, void *(*alloc)(size_t size));
