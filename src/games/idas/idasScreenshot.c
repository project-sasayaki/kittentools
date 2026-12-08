#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include <windows.h>

#include "idasScreenshot.h"
#include "idasScreenshotPng.h"
#include "../patchlib.h"
#include "../../config/config.h"
#include "../../elfLoader/symbol.h"
#include "../../elfLoader/memory.h"
#include "../../graphics/internalRes.h"
#include "../../log/log.h"

/* ===========================================================================
 * Set values
 * ========================================================================== */

#define IDAS_SS_STOCK_WIDTH    320u
#define IDAS_SS_STOCK_HEIGHT   240u
#define IDAS_SS_MIN_DIMENSION  64u
#define IDAS_SS_MAX_DIMENSION  4096u

#define IDAS_SS_SENT_SIZE      16u
#define IDAS_SS_UPLOAD_DELAY   10000u

/* How cGIFImage::pixels is turned into the PNG. */
#define IDAS_SS_COLOURS        IDAS_PNG_BGR
#define IDAS_SS_LANDSCAPE_TURN (IDAS_PNG_ROTATE_270 | IDAS_PNG_BOTTOM_UP)
#define IDAS_SS_PORTRAIT_TURN  (IDAS_PNG_AS_IS | IDAS_PNG_BOTTOM_UP)

#define IDAS_SS_ZLIB_LEVEL     6

/* Where every picture is kept, next to the game's settings. */
#define IDAS_SS_COPY_DIR       "kitten/screenshots"

/* The canvas, set by installIDASScreenshot(). */
static uint32_t g_canvasWidth, g_canvasHeight;

/* ===========================================================================
 * The game's objects
 * ========================================================================== */

/* cGIFImage. */
typedef struct
{
    uint8_t  *pixels;  
    uint32_t  width;    
    uint32_t  height;   
    void     *data;     
    uint32_t  size;    
} IDAS_GifImage;

#define IDAS_SS_JOB_COMPRESSOR  0x1C  
#define IDAS_SS_STATE           0x08   

/* _sTexture. */
#define IDAS_TEXTURE_HEIGHT  0x2C   
#define IDAS_TEXTURE_WIDTH   0x2E   

#define IDAS_TGA_PIXELS  0x00   
#define IDAS_TGA_SIZE    0x04   
#define IDAS_TGA_WIDTH   0x22
#define IDAS_TGA_HEIGHT  0x24 

/* ===========================================================================
 * The picture
 * ========================================================================== */

/* A copy of every picture as it goes out, to look at without a server. */
static void savePictureCopy(const uint8_t *png, uint32_t size)
{
    SYSTEMTIME now;
    char path[96];
    FILE *file;

    GetLocalTime(&now);
    snprintf(path, sizeof(path), "%s/screenshot_%04u%02u%02u_%02u%02u%02u_%03u.png",
             IDAS_SS_COPY_DIR, (unsigned)now.wYear, (unsigned)now.wMonth,
             (unsigned)now.wDay, (unsigned)now.wHour, (unsigned)now.wMinute,
             (unsigned)now.wSecond, (unsigned)now.wMilliseconds);
    /* kitten/ is there already, it holds config.ini; screenshots/ is made here. */
    CreateDirectoryA(IDAS_SS_COPY_DIR, NULL);

    file = fopen(path, "wb");
    if (!file)
    {
        log_warn(plfBridges, "IDAS screenshot: cannot write %s", path);
        return;
    }
    if (fwrite(png, 1, size, file) != size)
        log_warn(plfBridges, "IDAS screenshot: %s came out short", path);
    fclose(file);
    log_info(plfBridges, "IDAS screenshot: a copy is in %s", path);
}

#define IDAS_SS_SHOTS 8
static struct
{
    const void *compressor;
    int         portrait;
} g_shots[IDAS_SS_SHOTS];
static unsigned int g_shotsNext;

static int shotIsPortrait(const void *compressor)
{
    size_t i;

    for (i = 0; i < IDAS_SS_SHOTS; i++)
        if (g_shots[i].compressor == compressor)
            return g_shots[i].portrait;
    return 0;
}

static int (__cdecl *nextSSCompressorInitialize)(void *self, void *texture);
static int g_loadingShot;

static int __cdecl hookSSCompressorInitialize(void *self, void *texture)
{
    size_t i, slot = g_shotsNext++ % IDAS_SS_SHOTS;
    const uint8_t *tex = (const uint8_t *)texture;
    int portrait, result;

    for (i = 0; i < IDAS_SS_SHOTS && g_shots[i].compressor != self; i++)
        ;
    if (i < IDAS_SS_SHOTS)
        slot = i;    /* the same compressor again: what it had is replaced */
    portrait = tex &&
        *(const uint16_t *)(tex + IDAS_TEXTURE_WIDTH) < *(const uint16_t *)(tex + IDAS_TEXTURE_HEIGHT);
    g_shots[slot].compressor = self;
    g_shots[slot].portrait = portrait;

    g_loadingShot = portrait ? 2 : 1;
    result = nextSSCompressorInitialize(self, texture);
    g_loadingShot = 0;
    return result;
}

static int (__cdecl *nextSSCompressorOnCompress)(void *job);

static int __cdecl hookSSCompressorOnCompress(void *job)
{
    uint8_t *compressor;
    IDAS_GifImage *image;
    uint8_t *png;
    uint32_t width = 0, height = 0, size = 0;
    int portrait;
    clock_t start;

    if (!job)
        return 0;

    /* From here on the game's own GIF is not made: the picture does not go up, whatever
     * becomes of the PNG. */
    compressor = *(uint8_t **)((uint8_t *)job + IDAS_SS_JOB_COMPRESSOR);
    if (!compressor)
        return nextSSCompressorOnCompress(job);
    image = *(IDAS_GifImage **)compressor;

    portrait = shotIsPortrait(compressor);
    if (image && image->pixels && image->width && image->height &&
        image->width <= IDAS_SS_MAX_DIMENSION && image->height <= IDAS_SS_MAX_DIMENSION)
    {
        start = clock();
        png = idasPngEncode(image->pixels, image->width, image->height,
                            portrait ? IDAS_SS_PORTRAIT_TURN : IDAS_SS_LANDSCAPE_TURN,
                            IDAS_SS_COLOURS, IDAS_SS_ZLIB_LEVEL, hook_malloc, &width, &height, &size);
        if (png)
        {
            log_info(plfBridges, "IDAS screenshot: PNG %ux%u (%s shot), %u bytes, %u ms",
                     width, height, portrait ? "portrait" : "landscape", size,
                     (unsigned)((clock() - start) * 1000 / CLOCKS_PER_SEC));
            savePictureCopy(png, size);
            hook_free(png);
        }
        else
            log_warn(plfBridges, "IDAS screenshot: no PNG came of it");
    }
    else
        log_warn(plfBridges, "IDAS screenshot: nothing to make a picture of");

    if (!image)
        return 0;
    if (image->data)
        hook_free(image->data);
    image->data = hook_malloc(IDAS_SS_SENT_SIZE);
    if (image->data)
    {
        memset(image->data, 0, IDAS_SS_SENT_SIZE);
        image->size = IDAS_SS_SENT_SIZE;
    }
    else
    {
        /* Nothing to hand out, and the game's own GIF is not to go up either. */
        log_warn(plfBridges, "IDAS screenshot: out of memory, nothing is uploaded");
        image->size = 0;
    }
    *(int32_t *)(compressor + IDAS_SS_STATE) = 2;
    return 0;
}

static int (__cdecl *nextCaptorInitialize)(void *self, void *course, void *cars,
                                           void *ghost, uint32_t width, uint32_t height);

static int __cdecl hookCaptorInitialize(void *self, void *course, void *cars,
                                        void *ghost, uint32_t width, uint32_t height)
{
    int result;

    width = g_canvasWidth;
    height = g_canvasHeight;

    irBeginPinnedCreate();
    result = nextCaptorInitialize(self, course, cars, ghost, width, height);
    irEndPinnedCreate();
    return result;
}

static int (__cdecl *nextTgaImageInitialize)(void *self, const char *path);
static int __cdecl hookTgaImageInitialize(void *self, const char *path);

static bool installPngHook(void)
{
    bool ok = true;

    ok &= createHook(get_native_symbol_ptr(
                         "_ZN9cSSCaptor10initializeEP7cCourseRSt6vectorIP9cCarModelSaIS4_EEP14cGhostResourcemm"),
                     hookCaptorInitialize, (void **)&nextCaptorInitialize, "screenshot canvas");
    ok &= createHook(get_native_symbol_ptr("_ZN9cTGAImage10initializeEPKc"),
                     hookTgaImageInitialize, (void **)&nextTgaImageInitialize, "screenshot watermark");
    ok &= createHook(get_native_symbol_ptr("_ZN13cSSCompressor10initializeEPN8_sSerial9_sTextureE"),
                     hookSSCompressorInitialize, (void **)&nextSSCompressorInitialize, "screenshot shot");
    ok &= createHook(get_native_symbol_ptr("_ZN13cSSCompressor11_onCompressEP8cJobDesc"),
                     hookSSCompressorOnCompress, (void **)&nextSSCompressorOnCompress, "screenshot PNG");

    if (ok)
        log_info(plfBridges, "Installed IDAS screenshot hooks");
    
    return ok;
}

/* ===========================================================================
 * The watermark
 * ========================================================================== */

/* A watermark that changes nothing: for when the real one cannot be drawn. */
static uint8_t *blankWatermark(uint32_t width, uint32_t height)
{
    const size_t size = (size_t)width * height * 4u;
    uint8_t *pixels = hook_malloc(size);

    if (pixels)
        memset(pixels, 0, size);    /* alpha 0 all over */
    return pixels;
}

#define IDAS_SS_WATERMARK_TEXT     L"Project Sasayaki"
#define IDAS_SS_WATERMARK_FONT     L"Segoe UI"
#define IDAS_SS_WATERMARK_HEIGHT   32u   
#define IDAS_SS_WATERMARK_MARGIN   48u   
#define IDAS_SS_WATERMARK_EDGE     10     

/* A bitmap to draw on, its rows from the top, 32 bits a pixel, readable through bits. */
typedef struct
{
    HDC     dc;
    HBITMAP bitmap;
    HGDIOBJ oldBitmap;
    void   *bits;
    uint32_t width, height;
} IDAS_Canvas;

static bool canvasOpen(IDAS_Canvas *canvas, uint32_t width, uint32_t height)
{
    BITMAPINFO info;

    memset(canvas, 0, sizeof(*canvas));
    memset(&info, 0, sizeof(info));
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = (LONG)width;
    info.bmiHeader.biHeight = -(LONG)height;    /* negative: the first row is the top */
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;

    canvas->dc = CreateCompatibleDC(NULL);
    canvas->bitmap = canvas->dc ? CreateDIBSection(canvas->dc, &info, DIB_RGB_COLORS,
                                                   &canvas->bits, NULL, 0) : NULL;
    if (!canvas->bitmap)
    {
        if (canvas->dc)
            DeleteDC(canvas->dc);
        memset(canvas, 0, sizeof(*canvas));
        return false;
    }
    canvas->oldBitmap = SelectObject(canvas->dc, canvas->bitmap);
    canvas->width = width;
    canvas->height = height;
    SetBkMode(canvas->dc, TRANSPARENT);
    return true;
}

static void canvasClose(IDAS_Canvas *canvas)
{
    SelectObject(canvas->dc, canvas->oldBitmap);
    DeleteObject(canvas->bitmap);
    DeleteDC(canvas->dc);
    memset(canvas, 0, sizeof(*canvas));
}

static void canvasClear(IDAS_Canvas *canvas)
{
    memset(canvas->bits, 0, (size_t)canvas->width * canvas->height * 4u);
}

/* How much of a pixel the white text drawn covers: with the text white on black, its
 * red value. */
static uint8_t canvasCover(const IDAS_Canvas *canvas, uint32_t x, uint32_t y)
{
    return ((const uint8_t *)canvas->bits)[((size_t)y * canvas->width + x) * 4u];
}


static uint8_t *makeWatermark(uint32_t width, uint32_t height)
{
    IDAS_Canvas canvas;
    HFONT font;
    SIZE text;
    RECT box;
    uint32_t x, y, fontSize, margin, edge;
    size_t i;
    uint8_t *cover, *edgeCover, *out;
    int dx;
    /* Every shift within two pixels of the text: drawn one after another, together they
     * are its edge. */
    static const int offsets[13][2] = {{0, 0},
                                       {-1, 0}, {1, 0}, {0, -1}, {0, 1},
                                       {-1, -1}, {-1, 1}, {1, -1}, {1, 1},
                                       {-2, 0}, {2, 0}, {0, -2}, {0, 2}};

    fontSize = height / IDAS_SS_WATERMARK_HEIGHT;
    margin = height / IDAS_SS_WATERMARK_MARGIN;
    edge = IDAS_SS_WATERMARK_EDGE;
    if (!fontSize || !canvasOpen(&canvas, width, height))
        return NULL;

    /* The height is the character height, not the line height, so that the text is the size
     * asked for whatever the font's own spacing. */
    font = CreateFontW(-(int)fontSize, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, IDAS_SS_WATERMARK_FONT);
    if (!font)
    {
        canvasClose(&canvas);
        return NULL;
    }
    SelectObject(canvas.dc, font);
    SetTextColor(canvas.dc, RGB(255, 255, 255));
    if (!GetTextExtentPoint32W(canvas.dc, IDAS_SS_WATERMARK_TEXT,
                               (int)(sizeof(IDAS_SS_WATERMARK_TEXT) / sizeof(WCHAR)) - 1, &text))
    {
        DeleteObject(font);
        canvasClose(&canvas);
        return NULL;
    }

    /* Where the text goes. Should it not fit, it is moved in rather than cut off. */
    box.left = width > (uint32_t)text.cx + margin ? (LONG)(width - text.cx - margin) : 0;
    box.top = height > (uint32_t)text.cy + margin ? (LONG)(height - text.cy - margin) : 0;
    box.right = box.left + text.cx;
    box.bottom = box.top + text.cy;

    /* Only the box, grown by the edge, is looked at: on the right and below by twice the
     * edge, for the text is drawn at shifts up to one edge past its corner there. */
    box.left = box.left > (LONG)edge ? box.left - (LONG)edge : 0;
    box.top = box.top > (LONG)edge ? box.top - (LONG)edge : 0;
    if (box.right + 2 * (LONG)edge < (LONG)width)
        box.right += 2 * (LONG)edge;
    else
        box.right = (LONG)width;
    if (box.bottom + 2 * (LONG)edge < (LONG)height)
        box.bottom += 2 * (LONG)edge;
    else
        box.bottom = (LONG)height;

    cover = hook_malloc((size_t)(box.right - box.left) * (box.bottom - box.top) * 2u);
    if (!cover)
    {
        DeleteObject(font);
        canvasClose(&canvas);
        return NULL;
    }
    edgeCover = cover + (size_t)(box.right - box.left) * (box.bottom - box.top);
    memset(edgeCover, 0, (size_t)(box.right - box.left) * (box.bottom - box.top));

    /* The edge: the text drawn again at every shift around where it goes, keeping
     * where it reaches furthest. */
    for (dx = 0; dx < 13; dx++)
    {
        canvasClear(&canvas);
        TextOutW(canvas.dc, box.left + offsets[dx][0] + (LONG)edge,
                 box.top + offsets[dx][1] + (LONG)edge,
                 IDAS_SS_WATERMARK_TEXT,
                 (int)(sizeof(IDAS_SS_WATERMARK_TEXT) / sizeof(WCHAR)) - 1);
        GdiFlush();
        i = 0;
        for (y = (uint32_t)box.top; y < (uint32_t)box.bottom; y++)
            for (x = (uint32_t)box.left; x < (uint32_t)box.right; x++, i++)
            {
                uint8_t c = canvasCover(&canvas, x, y);

                if (c > edgeCover[i])
                    edgeCover[i] = c;
            }
    }

    /* The text itself. */
    canvasClear(&canvas);
    TextOutW(canvas.dc, box.left + (LONG)edge, box.top + (LONG)edge, IDAS_SS_WATERMARK_TEXT,
             (int)(sizeof(IDAS_SS_WATERMARK_TEXT) / sizeof(WCHAR)) - 1);
    GdiFlush();

    DeleteObject(font);
    SelectObject(canvas.dc, canvas.oldBitmap);    /* before the bitmap goes */

    out = hook_malloc((size_t)width * height * 4u);
    if (out)
    {
        /* All transparent to begin with: nothing of the picture is covered but the text. */
        memset(out, 0, (size_t)width * height * 4u);
        i = 0;
        for (y = (uint32_t)box.top; y < (uint32_t)box.bottom; y++)
            for (x = (uint32_t)box.left; x < (uint32_t)box.right; x++, i++)
            {
                uint8_t c = canvasCover(&canvas, x, y);
                uint8_t e = edgeCover[i];    /* the text and its edge, always the wider */
                /* The last row of the picture is the first in the buffer. */
                uint8_t *pixel = out + ((size_t)(height - 1u - y) * width + x) * 4u;

                pixel[0] = pixel[1] = pixel[2] = e ? (uint8_t)((255u * c + e / 2u) / e) : 0;
                pixel[3] = e;
            }
    }
    canvasClose(&canvas);
    hook_free(cover);
    return out;
}

static int loadWatermark(void *self, uint32_t width, uint32_t height)
{
    uint8_t *tga = (uint8_t *)self;
    uint8_t *replacement = makeWatermark(width, height);

    if (replacement)
        log_info(plfBridges, "IDAS screenshot: watermark \"%ls\" drawn %ux%u",
                 IDAS_SS_WATERMARK_TEXT, width, height);
    else
    {
        log_warn(plfBridges, "IDAS screenshot: the watermark could not be drawn, the picture has none");
        replacement = blankWatermark(width, height);
    }

    /* The game frees this buffer with operator delete[] when the cTGAImage goes out of
     * use: hook_malloc() is the matching half. */
    *(uint8_t **)(tga + IDAS_TGA_PIXELS) = replacement;
    *(uint32_t *)(tga + IDAS_TGA_SIZE) = width * height * 4u;
    *(uint16_t *)(tga + IDAS_TGA_WIDTH) = (uint16_t)width;
    *(uint16_t *)(tga + IDAS_TGA_HEIGHT) = (uint16_t)height;
    return replacement != NULL;
}

static int __cdecl hookTgaImageInitialize(void *self, const char *path)
{
    if (!g_loadingShot)
        return nextTgaImageInitialize(self, path);
    if (g_loadingShot == 2)    /* a tall picture: its watermark lies the other way */
        return loadWatermark(self, g_canvasHeight, g_canvasWidth);
    return loadWatermark(self, g_canvasWidth, g_canvasHeight);
}

/* ===========================================================================
 * The upload
 * ========================================================================== */
static void applyUploadDelay(void)
{
    setVariable((size_t)get_native_symbol_ptr("_ZN22Inid_ScreenShot_Client3exeEv") + 0x1E3,
                IDAS_SS_UPLOAD_DELAY);
}

void installIDASScreenshot(void)
{
    uint32_t height;
    bool hooked;

    if (!get_native_symbol_ptr("_ZN13cSSCompressor11_onCompressEP8cJobDesc"))
    {
        log_debug(plfBridges, "IDAS screenshot: this game has no screenshot pipeline");
        return;
    }

    height = Config.display.height;

    g_canvasHeight = height;
    g_canvasWidth = height / 3u * 4u;
    if (height < IDAS_SS_MIN_DIMENSION || g_canvasWidth < IDAS_SS_MIN_DIMENSION ||
        g_canvasHeight > IDAS_SS_MAX_DIMENSION || g_canvasWidth > IDAS_SS_MAX_DIMENSION)
    {
        log_warn(plfBridges, "IDAS screenshot: a window %upx tall gives no canvas, screenshots stay GIF",
                 height);
        g_canvasHeight = g_canvasWidth = 0;
        return;
    }

    hooked = installPngHook();
    if (hooked)
        applyUploadDelay();
}
