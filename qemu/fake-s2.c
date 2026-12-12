/*
 * 只给 QEMU 测试用：冒充版本目录里的第二级（\EFI\gk3boot\<版本>\gk3boot.efi），测第一级（efi/stage1/stage1.c）。
 *
 * 先打一行可被测试脚本认出的标记：自己所在的目录（LoadedImage 的 FilePath，证明第一级加载的是哪个文件）与
 * 收到的 LoadOptions（第一级交来的 gk3.s1= gk3.s1abi= gk3.ver= gk3.trial= gk3.s1why= 与转交的外层选项）。
 * 然后按编译时的 GK3_FAKE_S2_MODE（efi/Makefile 编出三份）：
 *   0 print   ResetSystem(EfiResetShutdown) 让 QEMU 退出（gk3-fake-s2-print.efi）
 *   1 return  立即返回 EFI_SUCCESS —— 第一级必须照样当作失败，改加载下一个候选（gk3-fake-s2-return.efi）
 *   2 reset   立即 ResetSystem(EfiResetCold)，冒充第二级早期卡死后被看门狗复位（gk3-fake-s2-reset.efi）
 */
#include "gk3efi.h"

#ifndef GK3_FAKE_S2_MODE
#define GK3_FAKE_S2_MODE 0
#endif
static const char *const kMode[] = {"print", "return", "reset"};

EFI_STATUS efi_main(EFI_HANDLE image, EFI_SYSTEM_TABLE *st)
{
    static char opts[1200], dir[200];
    static CHAR16 d16[160];
    EFI_LOADED_IMAGE_PROTOCOL *li = NULL;

    gk3efi_init(image, st);
    gk3_log_init(16384);
    opts[0] = dir[0] = 0;
    if (!EFI_ERROR(gk3_bs->HandleProtocol(image, (EFI_GUID *)&gk3_guid_loaded_image, (void **)&li)) && li) {
        if (li->LoadOptions)
            gk3_ucs2_to_ascii(li->LoadOptions, li->LoadOptionsSize / 2, opts, sizeof(opts));
        if (gk3_image_dir(li->FilePath, d16, sizeof(d16) / sizeof(d16[0])))
            gk3_ucs2_to_ascii(d16, sizeof(d16) / sizeof(d16[0]), dir, sizeof(dir));
    }
    gk3_logf("\nGK3-FAKE-S2 %s dir=\"%s\" load_options=\"%s\"\n", kMode[GK3_FAKE_S2_MODE], dir, opts);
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
