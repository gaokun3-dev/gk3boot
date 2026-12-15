/* 把执行端 fastboot.img 原样嵌进第二级（路径由 Makefile 的 -DFBIMG=… 给，来自 make 的 FASTBOOT_IMG）。
 * 没给时这一段是空的（gk3_fbimg_end == gk3_fbimg），第二级不带执行端。 */
    .section .rodata
    .balign 16
    .global gk3_fbimg
gk3_fbimg:
#ifdef FBIMG
    .incbin FBIMG
#endif
    .global gk3_fbimg_end
gk3_fbimg_end:
    .byte 0
    .section .note.GNU-stack,"",%progbits
