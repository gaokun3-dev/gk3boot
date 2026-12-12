/* gk3boot 的开机 Logo，见 logo.h。找表与解码在 libgk3core（core/src/bgrt.c，主机测试 test/test_bgrt.c）。 */
#include "logo.h"

/* MdePkg Guid/Acpi.h：EFI_ACPI_20_TABLE_GUID */
static const EFI_GUID guid_acpi20 = {0x8868e871, 0xe4f1, 0x11d3, {0xbc, 0x22, 0x00, 0x80, 0xc7, 0x3c, 0x88, 0x81}};

static bool g_tried;
static gk3_bgrt g_b;
static uint32_t g_w, g_h;
static uint8_t *g_px;               /* g_w*g_h 个 EFI_GRAPHICS_OUTPUT_BLT_PIXEL */

static bool logo_load(void)
{
    const uint8_t *rsdp = NULL;
    gk3_err e;

    if (g_tried)
        return g_px != NULL;
    g_tried = true;
    for (UINTN i = 0; i < gk3_st->NumberOfTableEntries; i++)
        if (gk3_guid_eq(&gk3_st->ConfigurationTable[i].VendorGuid, &guid_acpi20)) {
            rsdp = gk3_st->ConfigurationTable[i].VendorTable;
            break;
        }
    if ((e = gk3_bgrt_find(rsdp, &g_b)) != GK3_OK) {
        gk3_logd("logo: %s, %u BGRT: %s; nothing drawn\n", rsdp ? "ACPI 2.0 tables found" : "no ACPI 2.0 tables",
                 g_b.count, gk3_strerror(e));
        return false;
    }
    if ((e = gk3_bmp_size(g_b.bmp, g_b.bmp_len, &g_w, &g_h)) != GK3_OK) {
        gk3_logd("logo: BGRT %u of %u: the BMP is not usable: %s\n", g_b.index, g_b.count, gk3_strerror(e));
        return false;
    }
    if (!(g_px = gk3_alloc((size_t)g_w * g_h * 4))) {
        gk3_logd("logo: alloc %ux%u failed\n", g_w, g_h);
        return false;
    }
    if ((e = gk3_bmp_decode(g_b.bmp, g_b.bmp_len, g_px, (size_t)g_w * g_h)) != GK3_OK) {
        gk3_logd("logo: BGRT %u of %u: decoding the BMP failed: %s\n", g_b.index, g_b.count, gk3_strerror(e));
        gk3_free(g_px);
        g_px = NULL;
        return false;
    }
    gk3_logd("logo: BGRT %u of %u: %ux%u at %u,%u\n", g_b.index, g_b.count, g_w, g_h, g_b.x, g_b.y);
    return true;
}

static void fill_black(EFI_GRAPHICS_OUTPUT_PROTOCOL *gop, UINT32 x, UINT32 y, UINT32 w, UINT32 h)
{
    EFI_GRAPHICS_OUTPUT_BLT_PIXEL black = {0, 0, 0, 0};
    if (w && h)
        gop->Blt(gop, &black, EfiBltVideoFill, 0, 0, x, y, w, h, 0);
}

void gk3_logo_draw(const char *when)
{
    EFI_GRAPHICS_OUTPUT_PROTOCOL *gop = NULL;

    if (!logo_load())
        return;
    if (EFI_ERROR(gk3_bs->LocateProtocol((EFI_GUID *)&gk3_guid_gop, NULL, (void **)&gop)) || !gop || !gop->Mode ||
        !gop->Mode->Info) {
        gk3_logd("logo: no GOP, not drawn %s\n", when);
        return;
    }
    UINT32 W = gop->Mode->Info->HorizontalResolution, H = gop->Mode->Info->VerticalResolution;
    if (g_w > W || g_h > H) {
        gk3_logd("logo: %ux%u does not fit the %ux%u mode, not drawn %s\n", g_w, g_h, W, H, when);
        return;
    }
    UINT32 x = g_b.x, y = g_b.y;
    if (x > W - g_w || y > H - g_h) {   /* 固件画它时用的是另一个模式 */
        x = (W - g_w) / 2;
        y = (H - g_h) / 2;
    }
    /* 先涂 Logo 以外的四块，再画 Logo：屏幕上已是这幅画面时（固件的 Logo 还在）看不出任何变化，没有黑一下 */
    fill_black(gop, 0, 0, W, y);
    fill_black(gop, 0, y + g_h, W, H - y - g_h);
    fill_black(gop, 0, y, x, g_h);
    fill_black(gop, x + g_w, y, W - x - g_w, g_h);
    EFI_STATUS st = gop->Blt(gop, (EFI_GRAPHICS_OUTPUT_BLT_PIXEL *)g_px, EfiBltBufferToVideo, 0, 0, x, y, g_w, g_h, 0);
    gk3_logd("logo: drawn %s at %u,%u in %ux%u: %s\n", when, x, y, W, H, gk3_efi_strerror(st));
}
