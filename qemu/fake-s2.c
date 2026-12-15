/*
 * 只给 QEMU 测试用：冒充 boot_x 镜像 second 段里的第二级，测第一级（efi/stage1/stage1.c）。
 *
 * 带第二级的标记（GK3_S2_MARKER 后接 fake-print / fake-return / fake-reset），第一级的 gk3_s2img_check 因此认它。
 * 先打一行可被测试脚本认出的标记：LoadedImage 的 FilePath（第一级给的虚拟路径 \EFI\gk3boot\boot_<x>，证明加载的是
 * 哪一槽的 second 段）、外层这次写下的 LoaderEntrySelected 与收到的 LoadOptions（第一级交来的 gk3.s1* 与转交的外层
 * 选项）。然后按编译时的 GK3_FAKE_S2_MODE（efi/Makefile 编出三份）：
 *   0 print   ResetSystem(EfiResetShutdown) 让 QEMU 退出（gk3-fake-s2-print.efi）
 *   1 return  立即返回 EFI_SUCCESS —— 第一级必须当作失败，把这一槽标为不可启动、重新选槽（gk3-fake-s2-return.efi）
 *   2 reset   立即 ResetSystem(EfiResetCold)，冒充第二级早期卡死后被看门狗复位（gk3-fake-s2-reset.efi）
 */
#include "gk3efi.h"

#ifndef GK3_FAKE_S2_MODE
#define GK3_FAKE_S2_MODE 0
#endif
static const char *const kMode[] = {"print", "return", "reset"};
#if GK3_FAKE_S2_MODE == 1
#define FAKE_VER "fake-return"
#elif GK3_FAKE_S2_MODE == 2
#define FAKE_VER "fake-reset"
#else
#define FAKE_VER "fake-print"
#endif
/* 第一级据此认第二级（与 efi/boot/gk3boot.c 的 kS2Marker 同一写法，版本串换成模式名） */
__attribute__((used)) static const char kS2Marker[] = GK3_S2_MARKER FAKE_VER;

EFI_STATUS efi_main(EFI_HANDLE image, EFI_SYSTEM_TABLE *st)
{
    static char opts[1200], path[200], sel[128];
    static uint8_t buf[256];
    EFI_LOADED_IMAGE_PROTOCOL *li = NULL;
    UINTN sz = sizeof(buf);

    gk3efi_init(image, st);
    gk3_log_init(16384);
    opts[0] = path[0] = sel[0] = 0;
    if (!EFI_ERROR(gk3_bs->HandleProtocol(image, (EFI_GUID *)&gk3_guid_loaded_image, (void **)&li)) && li) {
        if (li->LoadOptions)
            gk3_ucs2_to_ascii(li->LoadOptions, li->LoadOptionsSize / 2, opts, sizeof(opts));
        gk3_dp_text(li->FilePath, path, sizeof(path));
    }
    if (!EFI_ERROR(gk3_getvar(u"LoaderEntrySelected", &gk3_guid_loader, NULL, buf, &sz)))
        gk3_ucs2_to_ascii((const CHAR16 *)buf, sz / 2, sel, sizeof(sel));
    gk3_logf("\nGK3-FAKE-S2 %s path=\"%s\" entry=\"%s\" load_options=\"%s\"\n", kMode[GK3_FAKE_S2_MODE], path, sel,
             opts);
#if GK3_FAKE_S2_MODE == 1
    gk3_logf("GK3-FAKE-S2 return: back to the first stage with EFI_SUCCESS\n");
    return EFI_SUCCESS;
#elif GK3_FAKE_S2_MODE == 2
    gk3_logf("GK3-FAKE-S2 reset: ResetSystem(EfiResetCold)\n");
    gk3_rt->ResetSystem(EfiResetCold, EFI_SUCCESS, 0, NULL);
#else
    gk3_logf("GK3-FAKE-S2 print: ResetSystem(EfiResetShutdown)\n");
    gk3_rt->ResetSystem(EfiResetShutdown, EFI_SUCCESS, 0, NULL);
#endif
    for (;;)
        gk3_bs->Stall(1000000);
    return EFI_SUCCESS;
}
