# gk3boot 的 UEFI 程序（aarch64 PE），在 scripts/gk3boot-build.Dockerfile 的容器里构建：
#
#   make -C efi                 → build/efi/{gk3boot,gk3boot-stage1,gk3probe,gk3probe-child,gk3-fake-*}.efi
#                                  （gk3boot.efi 是第二级，随 ROM 放进 boot 镜像的 second 段；gk3boot-stage1.efi 是
#                                   装到 ESP 上 \EFI\gk3boot\gk3boot.efi 的第一级）
#   make -C efi VERSION=<串>     探针里打印的版本（scripts/test-probe.sh 传 git 描述）
#   make -C efi BOOT_VERSION=<串> gk3boot 的版本（进 androidboot.bootloader=gk3boot-<串> 与两级的标记，
#                                              规则同 gk3_s2_ver_ok，不合规时构建失败；scripts/test-boot.sh 传
#                                              scripts/version.sh 的版本串）
#   make -C efi FASTBOOT_IMG=<路径> 把执行端 fastboot.img 嵌进第二级（scripts/build-prebuilt.sh 传
#                                              scripts/build-fastboot-img.sh 的产物）；不给时第二级不带执行端
#
# 工具链选 gnu-efi（Debian 包 gnu-efi 3.0.18）而不是 EDK2，理由见 README.md §8.3：
# 一个包、一条 gcc 命令就能把 freestanding 的 libgk3core 原样链进来；EDK2 要 BaseTools + .inf/.dsc
# 包装，而我们只用它几个协议结构体。这里只用 gnu-efi 的头文件、crt0 与 libgnuefi（自重定位），
# 不链接 libefi（GUID、格式化、设备路径都在 lib/gk3efi.c 自己写）。

GK3      := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))/..)
B        := $(GK3)/build/efi
VERSION  ?= dev
BOOT_VERSION ?= dev
# gk3boot 的 BCB 分派开关缺省值（条目 options 里的 gk3.dispatch=0|1 优先）。执行端与迁移早已同版发布，单一条目
# gk3-android.conf 不带 options，所以缺省开；改了要连同版本串一起变（.version 只跟 BOOT_VERSION，
# 这里改了请先 make clean）
DISPATCH_DEFAULT ?= 1
EFIINC   ?= /usr/include/efi
# 菜单的字形来源（Debian 包 unifont）；efi/boot/mkfont.py 只挑菜单用到的字
UNIFONT  ?= /usr/share/unifont/unifont.hex
EFILIB   ?= /usr/lib
CC       := gcc
LD       := ld
OBJCOPY  := objcopy

CFLAGS   := -std=gnu11 -O2 -g -fpic -fshort-wchar -fno-strict-aliasing -ffreestanding -fno-builtin \
            -fno-stack-protector -fno-stack-check -fno-merge-all-constants -fno-asynchronous-unwind-tables \
            -fno-unwind-tables -mgeneral-regs-only -mstrict-align \
            -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -Werror \
            -I$(EFIINC) -I$(EFIINC)/aarch64 -I$(GK3)/core/include -I$(GK3)/efi/lib -I$(GK3)/efi/probe
LDFLAGS  := -nostdlib -znocombreloc -z noexecstack -T $(EFILIB)/elf_aarch64_efi.lds -shared -Bsymbolic \
            --no-undefined --build-id=sha1 -L$(EFILIB) $(EFILIB)/crt0-efi-aarch64.o
LIBS     := -lgnuefi
# 只拷进 PE 的段（gnu-efi 的惯例）；--subsystem=10 = EFI application
SECTIONS := -j .text -j .sdata -j .data -j .dynamic -j .rodata -j .rel -j .rela -j .rel.* -j .rela.* -j .reloc

CORE_SRC := $(wildcard $(GK3)/core/src/*.c)
CORE_OBJ := $(patsubst $(GK3)/core/src/%.c,$(B)/core/%.o,$(CORE_SRC))
LIB_OBJ  := $(B)/lib/gk3efi.o
# 第二级用（第一级只链其中的 gk3disk 与 gk3bli）：找盘与 misc 读写、Boot Loader Interface 变量与文件设备路径、按键电平、
# 停止 EC 的开机看门狗（探针与 QEMU 测试用的假程序不链这几个）
BOOTLIB_OBJ := $(B)/lib/gk3disk.o $(B)/lib/gk3bli.o $(B)/lib/gk3keys.o $(B)/lib/gk3ecwdt.o
LIB_HDR  := $(wildcard $(GK3)/efi/lib/*.h)

# QEMU 测试用的假内核与假第二级总是有；探针、第二级、第一级的源码在才编
PROGS    := $(B)/gk3-fake-android.efi $(B)/gk3-fake-windows.efi \
            $(B)/gk3-fake-s2-print.efi $(B)/gk3-fake-s2-return.efi $(B)/gk3-fake-s2-reset.efi
ifneq ($(wildcard $(GK3)/efi/probe/gk3probe.c),)
PROGS    += $(B)/gk3probe.efi $(B)/gk3probe-child.efi
endif
ifneq ($(wildcard $(GK3)/efi/boot/gk3boot.c),)
PROGS    += $(B)/gk3boot.efi
endif
ifneq ($(wildcard $(GK3)/efi/stage1/stage1.c),)
PROGS    += $(B)/gk3boot-stage1.efi
endif

.PHONY: all clean check FORCE_BOOT_VERSION
all: $(PROGS) check

$(B)/core/%.o: $(GK3)/core/src/%.c $(GK3)/core/include/gk3core.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(B)/lib/%.o: $(GK3)/efi/lib/%.c $(LIB_HDR) $(GK3)/core/include/gk3core.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(B)/probe/%.o: $(GK3)/efi/probe/%.c $(GK3)/efi/lib/gk3efi.h $(GK3)/efi/probe/child_abi.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -DGK3PROBE_VERSION='"$(VERSION)"' -c $< -o $@

$(B)/boot/%.o: $(GK3)/efi/boot/%.c $(LIB_HDR) $(GK3)/efi/boot/handoff.h $(GK3)/core/include/gk3core.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -I$(GK3)/efi/boot -I$(B)/boot -DGK3BOOT_VERSION='"$(BOOT_VERSION)"' \
	    -DGK3BOOT_DISPATCH_DEFAULT=$(DISPATCH_DEFAULT) -c $< -o $@

# 版本串变了就重编 gk3boot.c（版本进二进制，也进 cmdline）：.version 只在内容变时才换 mtime。
# 版本串也进两级的标记（第一级按 gk3_s2_ver_ok 认第二级的标记）：规则同 gk3_s2_ver_ok（core/src/s1.c），不合规的
# 第二级第一级永远不加载，构建时就拒绝。经环境变量读、不拼进 shell 命令：串里的引号等字符不会改变 shell 的语义
export BOOT_VERSION
$(B)/boot/.version: FORCE_BOOT_VERSION
	@v=$$BOOT_VERSION; \
	case "$$v" in ""|.|..|*[!A-Za-z0-9._+-]*) v= ;; esac; \
	[ -n "$$v" ] && [ $${#v} -le 63 ] || { echo "✗ BOOT_VERSION=$$BOOT_VERSION 不合规（gk3_s2_ver_ok：1–63 个" \
	    "[A-Za-z0-9._+-]，不是 . 或 ..）" >&2; exit 1; }
	@mkdir -p $(dir $@)
	@echo '$(BOOT_VERSION)' | cmp -s - $@ || echo '$(BOOT_VERSION)' > $@
FORCE_BOOT_VERSION:
$(B)/boot/gk3boot.o: $(B)/boot/.version

# 执行端：FASTBOOT_IMG 的路径或内容变了就重新嵌入（.fbimg 记路径与 sha256，只在变时换 mtime）。必须是 gzip
# （执行端的 initramfs），预算 4 MiB（scripts/build-fastboot-img.sh 同样断言）
FASTBOOT_IMG ?=
FBIMG_MAX := 4194304
export FASTBOOT_IMG
$(B)/boot/.fbimg: FORCE_BOOT_VERSION
	@mkdir -p $(dir $@)
	@f=$$FASTBOOT_IMG; s=none; if [ -n "$$f" ]; then \
	    [ -s "$$f" ] || { echo "✗ FASTBOOT_IMG=$$f 不存在或为空" >&2; exit 1; }; \
	    [ "$$(head -c 2 "$$f" | od -An -tx1 | tr -d ' ')" = 1f8b ] || { echo "✗ FASTBOOT_IMG=$$f 不是 gzip" >&2; exit 1; }; \
	    [ $$(stat -c %s "$$f") -le $(FBIMG_MAX) ] || { echo "✗ FASTBOOT_IMG=$$f 超过 $(FBIMG_MAX) 字节" >&2; exit 1; }; \
	    s="$$(realpath "$$f") $$(sha256sum < "$$f" | cut -c1-64)"; fi; \
	echo "$$s" | cmp -s - $@ || echo "$$s" > $@
$(B)/boot/fbimg_blob.o: $(GK3)/efi/boot/fbimg_blob.S $(B)/boot/.fbimg
	@mkdir -p $(dir $@)
	$(CC) -c $(if $(FASTBOOT_IMG),-DFBIMG='"$(realpath $(FASTBOOT_IMG))"') $< -o $@

$(B)/boot/font_gen.h: $(GK3)/efi/boot/mkfont.py $(GK3)/efi/boot/menu.c
	@mkdir -p $(dir $@)
	python3 $< $(UNIFONT) $(GK3)/efi/boot/menu.c > $@.tmp && mv $@.tmp $@
$(B)/boot/menu.o: $(B)/boot/font_gen.h $(GK3)/efi/boot/menu.h
$(B)/boot/gk3boot.o: $(GK3)/efi/boot/menu.h $(GK3)/efi/boot/logo.h
$(B)/boot/logo.o: $(GK3)/efi/boot/logo.h

$(B)/gk3boot.so: $(B)/boot/gk3boot.o $(B)/boot/handoff.o $(B)/boot/menu.o $(B)/boot/logo.o $(B)/boot/fbimg_blob.o \
                 $(LIB_OBJ) $(BOOTLIB_OBJ) $(CORE_OBJ)
	$(LD) $(LDFLAGS) $^ -o $@ $(LIBS)

# 第一级：版本串同 BOOT_VERSION（同一提交构建），二进制里有 ASCII 标记 "gk3boot-stage1 <版本> s1abi=2"（postinstall
# 据此校验、判断 ESP 上的第一级要不要换）。只链用到的 libgk3core 目标文件（不链全部 CORE_OBJ），PE 不超过 64 KiB（check 断言）
S1_CORE_OBJ := $(addprefix $(B)/core/,util.o gpt.o blk.o bcb.o bcab.o vab.o gk3rec.o s1.o bootimg.o)
S1_MAX   := 65536
$(B)/stage1/%.o: $(GK3)/efi/stage1/%.c $(LIB_HDR) $(GK3)/core/include/gk3core.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -DGK3BOOT_VERSION='"$(BOOT_VERSION)"' -c $< -o $@
$(B)/stage1/stage1.o: $(B)/boot/.version

$(B)/gk3boot-stage1.so: $(B)/stage1/stage1.o $(LIB_OBJ) $(B)/lib/gk3disk.o $(B)/lib/gk3bli.o $(S1_CORE_OBJ)
	$(LD) $(LDFLAGS) $^ -o $@ $(LIBS)

$(B)/qemu/%.o: $(GK3)/qemu/%.c $(GK3)/efi/lib/gk3efi.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

# 测试 PE：故意不链 libgk3core / gk3efi，越小越好
$(B)/gk3probe-child.so: $(B)/probe/child.o
	$(LD) $(LDFLAGS) $^ -o $@ $(LIBS)

$(B)/probe/child_blob.o: $(GK3)/efi/probe/child_blob.S $(B)/gk3probe-child.efi
	@mkdir -p $(dir $@)
	$(CC) -c -DCHILD_PE='"$(B)/gk3probe-child.efi"' $< -o $@

$(B)/gk3probe.so: $(B)/probe/gk3probe.o $(B)/probe/child_blob.o $(LIB_OBJ) $(CORE_OBJ)
	$(LD) $(LDFLAGS) $^ -o $@ $(LIBS)

$(B)/gk3-fake-android.so: $(B)/qemu/fake-android.o $(LIB_OBJ) $(CORE_OBJ)
	$(LD) $(LDFLAGS) $^ -o $@ $(LIBS)

# 同一份源码换个标记，冒充 ESP 上的 \EFI\Microsoft\Boot\bootmgfw.efi：外层把它自动发现为 Windows 启动管理器的条目
# （systemd-boot 的 auto-windows、Visor 的 windows-boot-manager），qemu/run-boot-tests.sh 的 boot-corrupt-default、s1-s2-reset
# 与 visor-* 用它当"默认项是别的系统"，误启动了它时串口上有 GK3-FAKE-WINDOWS
$(B)/qemu/fake-windows.o: $(GK3)/qemu/fake-android.c $(GK3)/efi/lib/gk3efi.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -DGK3_FAKE_WHO='"WINDOWS"' -c $< -o $@

$(B)/gk3-fake-windows.so: $(B)/qemu/fake-windows.o $(LIB_OBJ) $(CORE_OBJ)
	$(LD) $(LDFLAGS) $^ -o $@ $(LIBS)

# 假第二级（测第一级，qemu/run-boot-tests.sh 的 s1-*、visor-boot；放进 boot_x 的 second 段）：同一份源码编三份，各带第二级的标记
$(B)/qemu/fake-s2-print.o $(B)/qemu/fake-s2-return.o $(B)/qemu/fake-s2-reset.o: $(GK3)/qemu/fake-s2.c $(GK3)/efi/lib/gk3efi.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -DGK3_FAKE_S2_MODE=$(if $(findstring print,$@),0,$(if $(findstring return,$@),1,2)) -c $< -o $@

$(B)/gk3-fake-s2-%.so: $(B)/qemu/fake-s2-%.o $(LIB_OBJ) $(CORE_OBJ)
	$(LD) $(LDFLAGS) $^ -o $@ $(LIBS)

$(B)/%.efi: $(B)/%.so
	$(OBJCOPY) $(SECTIONS) --target efi-app-aarch64 --subsystem=10 $< $@

# 产物自检：PE32+、aarch64、EFI application、段齐全；.so 里没有未解析的符号（--no-undefined 已保证，这里再看一眼）
check: $(PROGS)
	@for f in $^; do \
	    objdump -p $$f | grep -q 'Subsystem.*0000000a' || { echo "✗ $$f 不是 EFI application"; exit 1; }; \
	    objdump -p $$f | grep -q 'file format pei-aarch64-little' || { echo "✗ $$f：$$(file -b $$f)"; exit 1; }; \
	    objdump -p $$f | grep -q 'Magic.*020b' || { echo "✗ $$f 不是 PE32+"; exit 1; }; \
	    echo "✓ $$(basename $$f)  $$(stat -c %s $$f) 字节  $$(sha256sum $$f | cut -c1-16)…"; \
	done
	@f=$(B)/gk3boot-stage1.efi; if [ -f $$f ]; then \
	    n=$$(stat -c %s $$f); [ $$n -le $(S1_MAX) ] || { echo "✗ 第一级 $$n 字节，超过 $(S1_MAX)"; exit 1; }; \
	    LC_ALL=C grep -qaF 'gk3boot-stage1 $(BOOT_VERSION) s1abi=2' $$f || { echo "✗ 第一级里没有标记 gk3boot-stage1 $(BOOT_VERSION) s1abi=2"; exit 1; }; \
	    echo "✓ 第一级 $$n 字节（上限 $(S1_MAX)），标记 gk3boot-stage1 $(BOOT_VERSION) s1abi=2"; \
	fi
	@f=$(B)/gk3boot.efi; if [ -f $$f ]; then \
	    LC_ALL=C grep -qaF 'gk3boot-second s1abi=2 $(BOOT_VERSION)' $$f || { echo "✗ 第二级里没有标记 gk3boot-second s1abi=2 $(BOOT_VERSION)"; exit 1; }; \
	    echo "✓ 第二级 $$(stat -c %s $$f) 字节，标记 gk3boot-second s1abi=2 $(BOOT_VERSION)，执行端：$$(cat $(B)/boot/.fbimg)"; \
	fi

clean:
	rm -rf $(B)
