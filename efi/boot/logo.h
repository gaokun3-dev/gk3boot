/* gk3boot 的开机 Logo（规格 8.12，docs/single-entry.md §5）：按 ACPI BGRT 在原位重画固件开机时显示的 Logo。交给内核
 * 之后它一直留在屏幕上：正常启动 Android 时 cmdline 带 drm_client_lib.active=，内核不建 DRM 客户端（没有 fbcon），
 * msm 沿用固件留下的画面，直到 SurfaceFlinger 第一次用显示。仓库里不存华为的 Logo。 */
#ifndef GK3BOOT_LOGO_H
#define GK3BOOT_LOGO_H

#include "gk3efi.h"

/* 在当前 GOP 模式下画出：Logo 以外的区域涂黑，Logo 画在固件画它的位置（越出这个模式时居中，比屏幕大就不画）。
 * 第一次调用时找表、解码，之后重画同一份。没有可用的 BGRT 或没有 GOP 时只记日志、什么也不画。日志只进文件
 * （gk3_logd）：fail-open 之后 gk3_logf 会上屏幕，文字会压在 Logo 上。when 只用于日志。 */
void gk3_logo_draw(const char *when);

#endif
