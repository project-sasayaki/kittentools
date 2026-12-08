#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#include "idasScreenshotPng.h"

/* ===========================================================================
 * Checksums
 * ========================================================================== */

static uint32_t crcTable[256];
static int crcTableReady;

/* CRC-32 as PNG chunks carry it. */
static uint32_t crc32Buf(const uint8_t *p, size_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    size_t i;

    if (!__atomic_load_n(&crcTableReady, __ATOMIC_ACQUIRE))
    {
        /* Two threads may build the same table at once: they write the same values. */
        for (uint32_t k = 0; k < 256; k++)
        {
            uint32_t v = k;
            for (int bit = 0; bit < 8; bit++)
                v = (v & 1) ? (0xEDB88320u ^ (v >> 1)) : (v >> 1);
            crcTable[k] = v;
        }
        __atomic_store_n(&crcTableReady, 1, __ATOMIC_RELEASE);
    }

    for (i = 0; i < n; i++)
        c = crcTable[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

/* Adler-32 as a zlib stream ends with it. */
static uint32_t adler32Buf(const uint8_t *p, size_t n)
{
    uint32_t a = 1, b = 0;

    /* 5552 is the most bytes a and b can take in before they could pass 2^32. */
    while (n > 0)
    {
        size_t block = n < 5552 ? n : 5552;
        n -= block;
        while (block--)
        {
            a += *p++;
            b += a;
        }
        a %= 65521u;
        b %= 65521u;
    }
    return (b << 16) | a;
}

/* ===========================================================================
 * Deflate
 * ========================================================================== */

static size_t deflateStored(const uint8_t *src, size_t n, uint8_t *dst)
{
    size_t o = 0;
    size_t pos = 0;
    uint32_t adler;

    dst[o++] = 0x78;    /* CMF: deflate, 32K window */
    dst[o++] = 0x01;    /* FLG: no dictionary, check bits make it a multiple of 31 */
    do
    {
        size_t chunk = n - pos;
        if (chunk > 65535u)
            chunk = 65535u;
        dst[o++] = (uint8_t)(pos + chunk >= n ? 1 : 0);  /* BFINAL; BTYPE = stored */
        dst[o++] = (uint8_t)(chunk & 0xFF);
        dst[o++] = (uint8_t)((chunk >> 8) & 0xFF);
        dst[o++] = (uint8_t)(~chunk & 0xFF);
        dst[o++] = (uint8_t)((~chunk >> 8) & 0xFF);
        memcpy(dst + o, src + pos, chunk);
        o += chunk;
        pos += chunk;
    } while (pos < n);

    adler = adler32Buf(src, n);
    dst[o++] = (uint8_t)(adler >> 24);
    dst[o++] = (uint8_t)(adler >> 16);
    dst[o++] = (uint8_t)(adler >> 8);
    dst[o++] = (uint8_t)adler;
    return o;
}

/* ===========================================================================
 * Resampling
 * ========================================================================== */

/* A source pixel with its colours multiplied by its alpha, alpha last (all 0..255*255). */
static void texelPremultiplied(const uint8_t *p, uint32_t bytesPerPixel, uint32_t out[4])
{
    uint32_t a = bytesPerPixel == 4 ? p[3] : 255u;

    out[0] = p[0] * a;
    out[1] = p[1] * a;
    out[2] = p[2] * a;
    out[3] = a * 255u;
}

static uint32_t samplePosition(uint32_t n, uint32_t dstCount, uint32_t srcCount, uint32_t *base)
{
    uint32_t pos = (uint32_t)(((uint64_t)(2u * n + 1u) * srcCount * 256u) / (2u * dstCount));

    if (pos < 128u)
    {
        *base = 0;
        return 0;
    }
    pos -= 128u;
    *base = pos >> 8;
    return pos & 0xFFu;
}

uint8_t *idasImageResampleBgra(const uint8_t *pixels, uint32_t width, uint32_t height,
                               uint32_t bytesPerPixel, uint32_t dstWidth, uint32_t dstHeight,
                               int topFirst, void *(*alloc)(size_t size))
{
    const size_t srcStride = (size_t)width * bytesPerPixel;
    const size_t dstStride = (size_t)dstWidth * 4u;
    uint8_t *dst;

    if (!width || !height || !dstWidth || !dstHeight || (bytesPerPixel != 3 && bytesPerPixel != 4))
        return NULL;
    dst = alloc(dstStride * dstHeight);
    if (!dst)
        return NULL;

    for (uint32_t y = 0; y < dstHeight; y++)
    {
        uint32_t y0, ty, y1;
        const uint8_t *row0, *row1;
        uint8_t *out = dst + (size_t)y * dstStride;

        ty = samplePosition(y, dstHeight, height, &y0);
        if (topFirst)
        {
            /* The rows are counted from the top: the next one down is the row before. */
            y0 = height - 1u - y0;
            y1 = y0 > 0 ? y0 - 1u : y0;
        }
        else
            y1 = y0 + 1u < height ? y0 + 1u : y0;
        row0 = pixels + (size_t)y0 * srcStride;
        row1 = pixels + (size_t)y1 * srcStride;

        for (uint32_t x = 0; x < dstWidth; x++, out += 4)
        {
            uint32_t x0, x1, tx, t00[4], t10[4], t01[4], t11[4], value[4], a;

            tx = samplePosition(x, dstWidth, width, &x0);
            x1 = x0 + 1u < width ? x0 + 1u : x0;
            texelPremultiplied(row0 + (size_t)x0 * bytesPerPixel, bytesPerPixel, t00);
            texelPremultiplied(row0 + (size_t)x1 * bytesPerPixel, bytesPerPixel, t10);
            texelPremultiplied(row1 + (size_t)x0 * bytesPerPixel, bytesPerPixel, t01);
            texelPremultiplied(row1 + (size_t)x1 * bytesPerPixel, bytesPerPixel, t11);

            for (uint32_t k = 0; k < 4; k++)
            {
                uint32_t top = (t00[k] * (256u - tx) + t10[k] * tx) >> 8;
                uint32_t bottom = (t01[k] * (256u - tx) + t11[k] * tx) >> 8;
                value[k] = (top * (256u - ty) + bottom * ty) >> 8;
            }

            /* The colours go back from multiplied by alpha to 0..255. */
            a = value[3];
            for (uint32_t k = 0; k < 3; k++)
            {
                out[k] = (uint8_t)(a == 65025u ? value[k] / 255u
                                   : a ? (value[k] * 255u + a / 2u) / a : 0u);
            }
            out[3] = (uint8_t)(a / 255u);
        }
    }
    return dst;
}

/* ===========================================================================
 * PNG
 * ========================================================================== */

#define PNG_BYTES_PER_PIXEL 3
#define PNG_HEAD            3u     /* 0 bytes before a line: the pixel before the first one */

static void putBe32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

/* Writes the length and the type of a chunk, and returns where its data goes. */
static uint8_t *chunkBegin(uint8_t *p, const char *type, uint32_t length)
{
    putBe32(p, length);
    memcpy(p + 4, type, 4);
    return p + 8;
}

/* chunk is where a chunk begins and data where its data ends: writes the CRC after it. */
static void chunkEnd(uint8_t *chunk, const uint8_t *data)
{
    putBe32((uint8_t *)data, crc32Buf(chunk + 4, 4 + (size_t)(data - (chunk + 8))));
}

/* Copies one pixel, red first as the PNG wants it. */
static void copyPixel(uint8_t *to, const uint8_t *from, IDAS_PngColours colours)
{
    if (colours == IDAS_PNG_BGR)
    {
        to[0] = from[2];
        to[1] = from[1];
        to[2] = from[0];
    }
    else
        memcpy(to, from, 3);
}

/* The source pixel that lands on (x, y) of the turned picture. */
static const uint8_t *turnedPixel(const uint8_t *pixels, uint32_t width, uint32_t height,
                                  IDAS_PngOrientation turn, int bottomUp, uint32_t x, uint32_t y)
{
    uint32_t sx, sy;

    if (turn == IDAS_PNG_ROTATE_90)
    {
        sx = y;
        sy = height - 1u - x;
    }
    else if (turn == IDAS_PNG_ROTATE_180)
    {
        sx = width - 1u - x;
        sy = height - 1u - y;
    }
    else
    {
        sx = width - 1u - y;
        sy = x;
    }
    if (bottomUp)
        sy = height - 1u - sy;
    return pixels + ((size_t)sy * width + sx) * PNG_BYTES_PER_PIXEL;
}

static size_t filterLine(int type, const uint8_t *cur, const uint8_t *above, int n, uint8_t *out)
{
    size_t cost = 0;

    /* Both lines have three 0 bytes before them: the pixel before the first one. */
    switch (type)
    {
        case 1:    /* Sub */
            for (int i = 0; i < n; i++)
                out[i] = (uint8_t)(cur[i] - cur[i - PNG_BYTES_PER_PIXEL]);
            break;
        case 2:    /* Up */
            for (int i = 0; i < n; i++)
                out[i] = (uint8_t)(cur[i] - above[i]);
            break;
        case 3:    /* Average */
            for (int i = 0; i < n; i++)
                out[i] = (uint8_t)(cur[i] - ((cur[i - PNG_BYTES_PER_PIXEL] + above[i]) >> 1));
            break;
        case 4:    /* Paeth */
            for (int i = 0; i < n; i++)
            {
                int a = cur[i - PNG_BYTES_PER_PIXEL], b = above[i], c = above[i - PNG_BYTES_PER_PIXEL];
                int p = a + b - c;
                int pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);

                out[i] = (uint8_t)(cur[i] - (pa <= pb && pa <= pc ? a : pb <= pc ? b : c));
            }
            break;
        default:   /* None */
            memcpy(out, cur, (size_t)n);
            break;
    }
    for (int i = 0; i < n; i++)
        cost += out[i] < 128 ? out[i] : 256 - out[i];
    return cost;
}

static void writeScanline(uint8_t *out, const uint8_t *cur, const uint8_t *above,
                          uint8_t *trial, int n)
{
    size_t best = SIZE_MAX;

    for (int type = 0; type < 5; type++)
    {
        size_t cost = filterLine(type, cur, above, n, trial);

        if (cost < best)
        {
            best = cost;
            *out = (uint8_t)type;
            memcpy(out + 1, trial, (size_t)n);
        }
    }
}

uint8_t *idasPngEncode(const uint8_t *pixels, uint32_t width, uint32_t height,
                       IDAS_PngOrientation orientation, IDAS_PngColours colours, int level,
                       void *(*alloc)(size_t size),
                       uint32_t *outWidth, uint32_t *outHeight, uint32_t *outSize)
{
    const IDAS_PngOrientation turn = (IDAS_PngOrientation)(orientation & ~IDAS_PNG_BOTTOM_UP);
    const int bottomUp = (orientation & IDAS_PNG_BOTTOM_UP) != 0;
    const int swapped = turn == IDAS_PNG_ROTATE_90 || turn == IDAS_PNG_ROTATE_270;
    const uint32_t pictureWidth = swapped ? height : width;
    const uint32_t pictureHeight = swapped ? width : height;
    const size_t stride = (size_t)pictureWidth * PNG_BYTES_PER_PIXEL;
    const size_t rawLength = (size_t)pictureHeight * (stride + 1u);
    /* Room for either deflate stream: compress2() takes at most rawLength / 100 + 13 more. */
    const size_t bound = rawLength + rawLength / 100u + 4096u;
    const size_t lineLength = stride + PNG_HEAD;
    uint8_t *raw, *stream, *lines, *png;
    size_t streamLength = 0;

    if (!pictureWidth || !pictureHeight)
        return NULL;

    raw = (uint8_t *)malloc(rawLength);
    stream = (uint8_t *)malloc(bound);

    lines = (uint8_t *)malloc(lineLength * 3u);
    png = NULL;
    if (raw && stream && lines)
    {
        uint8_t *above = lines + PNG_HEAD, *cur = above + lineLength, *trial = cur + lineLength;

        memset(lines, 0, lineLength * 3u);
        for (uint32_t y = 0; y < pictureHeight; y++)
        {
            uint8_t *p = cur;

            if (turn == IDAS_PNG_AS_IS)
            {
                /* A row is a line of the picture, whichever end the rows start from. */
                const uint8_t *row = pixels + (size_t)(bottomUp ? pictureHeight - 1u - y : y) * stride;

                if (colours == IDAS_PNG_RGB)
                    memcpy(p, row, stride);
                else
                    for (uint32_t x = 0; x < pictureWidth; x++, p += 3, row += 3)
                        copyPixel(p, row, colours);
            }
            else
            {
                for (uint32_t x = 0; x < pictureWidth; x++, p += 3)
                    copyPixel(p, turnedPixel(pixels, width, height, turn, bottomUp, x, y), colours);
            }
            writeScanline(raw + (size_t)y * (stride + 1u), cur, above, trial, (int)stride);

            /* The line just written is the one above the next. */
            p = above;
            above = cur;
            cur = p;
        }

        if (level >= 0)
        {
            uLongf length = (uLongf)bound;
            if (compress2(stream, &length, raw, (uLong)rawLength, level) == Z_OK)
                streamLength = (size_t)length;
        }
        if (streamLength == 0)
            streamLength = deflateStored(raw, rawLength, stream);

        /* signature | IHDR | IDAT | IEND */
        png = (uint8_t *)alloc(8u + 25u + 12u + streamLength + 12u);
        if (png)
        {
            uint8_t *at = png, *chunk, *data;

            memcpy(at, "\x89PNG\r\n\x1a\n", 8);
            at += 8;

            chunk = at;
            data = chunkBegin(at, "IHDR", 13);
            putBe32(data, pictureWidth);
            putBe32(data + 4, pictureHeight);
            data[8] = 8;    /* bit depth */
            data[9] = 2;    /* colour type: truecolour RGB */
            data[10] = 0;   /* compression: deflate */
            data[11] = 0;   /* filter method: None */
            data[12] = 0;   /* interlace: none */
            chunkEnd(chunk, data + 13);
            at = data + 17;

            chunk = at;
            data = chunkBegin(at, "IDAT", (uint32_t)streamLength);
            memcpy(data, stream, streamLength);
            chunkEnd(chunk, data + streamLength);
            at = data + streamLength + 4;

            chunk = at;
            data = chunkBegin(at, "IEND", 0);
            chunkEnd(chunk, data);
            at = data + 4;

            *outWidth = pictureWidth;
            *outHeight = pictureHeight;
            *outSize = (uint32_t)(at - png);
        }
    }
    free(lines);
    free(raw);
    free(stream);
    return png;
}
