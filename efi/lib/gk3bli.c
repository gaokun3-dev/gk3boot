/* gk3bli：Boot Loader Interface 变量与文件设备路径（见 gk3bli.h）。从第二级的 loader_var_set 与
 * chain_windows 抽出来，第一级用同一套写法。 */
#include "gk3bli.h"

EFI_STATUS gk3_bli_set(const CHAR16 *name, const char *val)
{
    static CHAR16 v[96];
    static uint8_t back[200];
    UINTN bsz = sizeof(back);
    UINT32 battr = 0;
    EFI_STATUS st;
    if (!val) {
        st = gk3_setvar(name, &gk3_guid_loader, GK3_BLI_ATTR, NULL, 0);
        if (EFI_ERROR(st) && st != EFI_NOT_FOUND)
            return st;
        st = gk3_getvar(name, &gk3_guid_loader, NULL, back, &bsz);
        return st == EFI_NOT_FOUND ? EFI_SUCCESS : EFI_ERROR(st) && st != EFI_BUFFER_TOO_SMALL ? st : EFI_DEVICE_ERROR;
    }
    size_t n = gk3_strlen(val);
    if (n + 1 > sizeof(v) / sizeof(v[0]))
        return EFI_BAD_BUFFER_SIZE;
    for (size_t i = 0; i <= n; i++)
        v[i] = (CHAR16)(unsigned char)val[i];
    UINTN size = (n + 1) * sizeof(CHAR16);
    st = gk3_setvar(name, &gk3_guid_loader, GK3_BLI_ATTR, v, size);
    if (EFI_ERROR(st))
        return st;
    st = gk3_getvar(name, &gk3_guid_loader, &battr, back, &bsz);
    if (EFI_ERROR(st))
        return st;
    return bsz == size && !gk3_memcmp(back, v, size) && battr == GK3_BLI_ATTR ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}

EFI_STATUS gk3_bli_get(const CHAR16 *name, char *out, size_t cap)
{
    static uint8_t buf[512];
    if (!cap)
        return EFI_BAD_BUFFER_SIZE;
    out[0] = 0;
    if (cap > 256)
        cap = 256;
    UINTN sz = 2 * (cap - 1);
    gk3_memset(buf, 0, sizeof(buf));
    EFI_STATUS st = gk3_getvar(name, &gk3_guid_loader, NULL, buf, &sz);
    if (EFI_ERROR(st))
        return st;
    gk3_ucs2_to_ascii((const CHAR16 *)buf, sz / 2, out, cap);
    return EFI_SUCCESS;
}

bool gk3_bli_features(uint64_t *out)
{
    uint8_t b[8];
    UINTN sz = sizeof(b);
    *out = 0;
    if (EFI_ERROR(gk3_getvar(u"LoaderFeatures", &gk3_guid_loader, NULL, b, &sz)) || sz != sizeof(b))
        return false;
    *out = gk3_le64(b);
    return true;
}

EFI_DEVICE_PATH_PROTOCOL *gk3_file_dp(EFI_HANDLE dev, const CHAR16 *path)
{
    const EFI_DEVICE_PATH_PROTOCOL *d = dev ? gk3_dp_of(dev) : NULL;
    size_t dl = gk3_dp_size(d), fl = (gk3_strlen16(path) + 1) * sizeof(CHAR16);
    if (dl < 4 || 4 + fl > 0xffff)
        return NULL;
    dl -= 4;                                   /* 去掉结束节点 */
    uint8_t *dp = gk3_alloc(dl + 4 + fl + 4);
    if (!dp)
        return NULL;
    gk3_memcpy(dp, d, dl);
    uint8_t *f = dp + dl;
    f[0] = 4, f[1] = 4, f[2] = (uint8_t)(4 + fl), f[3] = (uint8_t)((4 + fl) >> 8);   /* MEDIA_FILEPATH_DP */
    gk3_memcpy(f + 4, path, fl);
    f += 4 + fl;
    f[0] = 0x7f, f[1] = 0xff, f[2] = 4, f[3] = 0;                                     /* 结束节点 */
    return (EFI_DEVICE_PATH_PROTOCOL *)dp;
}
