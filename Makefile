ENV ?= demo
ENVDIR := env/$(ENV)

HOSTARCH_RAW := $(shell uname -m)
ifneq ($(filter aarch64 arm64 armv8l,$(HOSTARCH_RAW)),)
  HOSTARCH := aarch64
else ifneq ($(filter i386 i486 i586 i686,$(HOSTARCH_RAW)),)
  HOSTARCH := x86
else
  HOSTARCH := x86_64
endif
# Parallelize independent build targets by default; callers can override with JOBS=N or -jN.
JOBS ?= 8
MAKEFLAGS += -j$(JOBS)
NEEDS_ENV := $(filter-out help new-env new-device clean,$(or $(MAKECMDGOALS),all))
ifneq ($(NEEDS_ENV),)
  ifeq ($(wildcard $(ENVDIR)/chiffon.conf),)
    $(error No environment 'env/$(ENV)/chiffon.conf'. Create one with:  make new-env NAME=$(ENV))
  endif
  include $(ENVDIR)/chiffon.conf
endif
ARCH   := $(strip $(or $(ARCH),auto))
ifeq ($(ARCH),auto)
  ARCH := $(HOSTARCH)
endif
DEVICE := $(strip $(or $(DEVICE),qemu))
FS     := $(strip $(or $(FS),ext4))
SIZE   := $(strip $(SIZE))
MBR    := $(strip $(MBR))
CROSS  ?= $(if $(filter $(ARCH),x86),,$(if $(filter-out $(HOSTARCH),$(ARCH)),$(ARCH)-linux-gnu-))

ifeq ($(filter $(ARCH),x86 x86_64 aarch64),)
  $(error ARCH must be x86, x86_64 or aarch64 (got '$(ARCH)'))
endif
ifeq ($(filter $(FS),ext2 ext3 ext4 initramfs),)
  $(error FS must be ext2, ext3, ext4 or initramfs (got '$(FS)'))
endif
ifeq ($(ENV):$(FS),milkos2:initramfs)
  $(error milkOS 2 requires a disk root filesystem; use FS=ext4)
endif

# ---- board: custom (env/<ENV>/device/<DEVICE>) wins over built-in (device/<ARCH>/<DEVICE>) ----
BOARD_ARCH := $(if $(filter x86,$(ARCH)),x86_64,$(ARCH))
BOARD_DIR := $(firstword $(wildcard $(ENVDIR)/device/$(DEVICE)) $(wildcard device/$(ARCH)/$(DEVICE)) $(wildcard device/$(BOARD_ARCH)/$(DEVICE)))
ifneq ($(NEEDS_ENV),)
  ifeq ($(BOARD_DIR),)
    $(error No board '$(DEVICE)' for $(ARCH). Built in: $(notdir $(wildcard device/$(ARCH)/*)). Custom: make new-device ENV=$(ENV) DEVICE=$(DEVICE))
  endif
  -include $(BOARD_DIR)/board.mk
endif
ifeq ($(ARCH),aarch64)
  LOAD_ADDR ?= 0x40080000
  BOOT_DEVICE_GB_MASK ?= 0x1
endif

BUILD ?= build
B := $(BUILD)/$(ENV)/$(ARCH)-$(DEVICE)
# host helper (cpio writer): located/built lazily by tools/hosttool.sh; falls back to $$TMPDIR if BUILD is noexec
MKCPIO = $$(sh tools/hosttool.sh "$(BUILD)" "$(HOSTCC)")
ifeq ($(CC),cc)
  CC := $(CROSS)gcc
endif
ifeq ($(origin LD),default)
  LD := $(CROSS)ld $(if $(filter x86,$(ARCH)),-m elf_i386)
endif
OBJCOPY ?= $(CROSS)objcopy
HOSTCC ?= cc

# Resource profile.  full = desktop-sized tables (default).  tiny = fits a 1 MiB machine
# (see the budget comments in include/kernel.h).  MAXRAM (MiB) bounds the physical frame bitmap.
PROFILE := $(strip $(or $(PROFILE),full))
ifeq ($(filter $(PROFILE),full tiny),)
  $(error PROFILE must be full or tiny (got '$(PROFILE)'))
endif
MAXRAM  := $(strip $(or $(MAXRAM),4096))
PROFILE_FLAGS := -DCHI_MAXFRAMES=$(shell echo $$(( $(MAXRAM) * 256 )))
ifeq ($(PROFILE),tiny)
  PROFILE_FLAGS += -DCHI_TINY=1 -DMAX_CPUS=2
  PERSIST_KB ?= 128
endif
PERSIST_KB ?= 4096                  # write-back log size on disk (must match persist.c)
# RAMCAP (MiB): the kernel uses at most this much of the RAM the machine reports (0/empty = all)
RAMCAP := $(strip $(RAMCAP))
ifneq ($(RAMCAP),)
  PROFILE_FLAGS += -DCHI_RAM_CAP_MB=$(RAMCAP)
endif
CFLAGS += $(PROFILE_FLAGS)
CFLAGS := -std=gnu11 -O2 -g -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -ffreestanding -fno-builtin \
          -fno-pic -fno-pie -fstack-protector-strong \
          $(shell $(CC) -fno-tree-loop-distribute-patterns -E -x c /dev/null -o /dev/null 2>/dev/null && echo -fno-tree-loop-distribute-patterns) \
          -fno-asynchronous-unwind-tables -mgeneral-regs-only -Iinclude -Iarch/$(ARCH) -I$(BOARD_DIR) $(PROFILE_FLAGS)
ifeq ($(ARCH),x86_64)
  CFLAGS += -mno-red-zone -mcmodel=kernel -mstack-protector-guard=global
  KEXT := bin
else ifeq ($(ARCH),x86)
  CFLAGS += -m32 -mno-sse -mno-mmx -mstack-protector-guard=global
  KEXT := bin
else
  CFLAGS += -mcmodel=small -mstrict-align -mno-outline-atomics -DBOOT_DEVICE_GB_MASK=$(BOOT_DEVICE_GB_MASK) \
            -DIMAGE_TEXT_OFFSET=$(shell printf '0x%x' $$(( $(LOAD_ADDR) & 0x1fffff )))
  KEXT := bin
endif
# header dependency files: editing a header (or a .c file that #includes another) rebuilds what uses it
CFLAGS += -MMD -MP
NOWARN := $(shell $(LD) --help 2>/dev/null | grep -q no-warn-rwx-segments && echo --no-warn-rwx-segments)
LDFLAGS := -z noexecstack $(NOWARN) -nostdlib -static -no-pie -z max-page-size=4096 \
           $(if $(LOAD_ADDR),--defsym=LOAD_ADDR=$(LOAD_ADDR)) -T arch/$(ARCH)/linker.ld

KERNEL := $(B)/chiffon.$(KEXT)
DISKIMG := $(if $(filter initramfs,$(FS)),,$(B)/disk.img)
DISK    := $(DISKIMG)
DISKARGS = $(if $(DISK),$(DISKARGS_FMT))
ISO := $(B)/chiffon-$(ENV)-$(ARCH).iso

DRIVER_ARCH := $(if $(filter x86,$(ARCH)),x86_64,$(ARCH))
ARCH_SHARED := $(if $(filter x86,$(ARCH)),arch/x86_64/cpuid.c)
SRC_K := $(wildcard kernel/*.c) $(wildcard arch/$(ARCH)/*.c) $(ARCH_SHARED) $(wildcard drivers/$(DRIVER_ARCH)/*.c)
SRC_S := $(wildcard arch/$(ARCH)/*.S) kernel/initrd.S
SRC_B := $(wildcard $(BOARD_DIR)/*.c) $(wildcard $(BOARD_DIR)/*.S)
OBJ := $(patsubst %.c,$(B)/%.o,$(SRC_K)) $(patsubst %.S,$(B)/%.o,$(SRC_S)) \
       $(patsubst $(BOARD_DIR)/%,$(B)/board/%.o,$(basename $(SRC_B)))
OBJ := $(sort $(OBJ))

# compiler for user programs (override e.g. UCC="clang --target=aarch64-linux-gnu")
UCC ?= $(CROSS)gcc
UCFLAGS := -static -nostdlib -ffreestanding -fno-builtin -fno-stack-protector -fno-pic -no-pie -O2 \
           $(shell $(UCC) -fno-tree-loop-distribute-patterns -E -x c /dev/null -o /dev/null 2>/dev/null && echo -fno-tree-loop-distribute-patterns) \
           -Wno-unused-command-line-argument -Iuserland -Iinclude
ifeq ($(ARCH),x86)
  UCFLAGS += -m32
endif
USER_SRC := $(wildcard $(ENVDIR)/src/*.c)
USER_BIN := $(patsubst $(ENVDIR)/src/%.c,$(B)/userland/%,$(USER_SRC))
ifeq ($(ENV),milkos2)
ifneq ($(filter $(ARCH),aarch64 x86_64),)
USER_BIN += $(B)/userland/oom-supervise $(B)/userland/oom-workload
endif
endif
ifneq ($(filter $(ENV),demo milkos),)
USER_BIN += $(B)/userland/vm-probe $(B)/userland/clock-probe $(B)/userland/hid-probe
endif
ENV_FILES := $(shell find $(ENVDIR)/rootfs -type f 2>/dev/null) $(wildcard $(ENVDIR)/build.sh)

.DEFAULT_GOAL := all
ifeq ($(ARCH),x86)
all: $(KERNEL) $(DISKIMG) $(ISO)
else
all: $(KERNEL) $(DISKIMG)
endif
	@echo ""
	@echo "Built env '$(ENV)': $(ARCH) / $(DEVICE) / $(FS)"
	@echo "  kernel: $(KERNEL)$(if $(DISKIMG),\n  disk:   $(DISKIMG))"
	@echo "  run:    make run ENV=$(ENV)"

$(B)/chiffon.elf: $(OBJ) arch/$(ARCH)/linker.ld
	@mkdir -p $(dir $@)
	$(LD) $(LDFLAGS) -o $@ $(OBJ)
$(B)/chiffon.bin: $(B)/chiffon.elf
	$(OBJCOPY) -O binary $< $@

$(B)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@
$(B)/board/%.o: $(BOARD_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@
$(B)/board/%.o: $(BOARD_DIR)/%.S
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@
$(B)/%.o: %.S
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -DINITRD_FILE='"$(abspath $(B)/initramfs.cpio)"' -c $< -o $@
$(B)/kernel/initrd.o: $(B)/initramfs.cpio
ifneq ($(filter x86_64,$(ARCH))$(filter $(B)/userland/drvloader,$(USER_BIN)),)
$(B)/kernel/initrd.o: CFLAGS += -DHID_SERVER_FILE='"$(abspath $(B)/embedded/hidserver)"'
$(B)/kernel/initrd.o: $(B)/embedded/hidserver
$(B)/embedded/hidserver: userland/hidserver.c include/drivers/hid_keyboard.h userland/libchiffon.h include/uapi/chiffon_abi.h
	@mkdir -p $(dir $@)
	$(UCC) $(UCFLAGS) -o $@ $<
ifeq ($(filter $(B)/userland/drvloader,$(USER_BIN)),)
$(B)/kernel/initrd.o: CFLAGS += -DDRIVER_LOADER_FILE='"$(abspath $(B)/embedded/drvloader)"'
$(B)/kernel/initrd.o: $(B)/embedded/drvloader
$(B)/embedded/drvloader: env/demo/src/drvloader.c userland/libchiffon.h include/uapi/chiffon_abi.h
	@mkdir -p $(dir $@)
	$(UCC) $(UCFLAGS) -o $@ $<
endif
endif
ifneq ($(filter $(B)/userland/drvloader,$(USER_BIN)),)
ifneq ($(filter $(B)/userland/fbserver,$(USER_BIN)),)
$(B)/kernel/initrd.o: CFLAGS += -DDRIVER_LOADER_FILE='"$(abspath $(B)/userland/drvloader)"' -DFB_SERVER_FILE='"$(abspath $(B)/userland/fbserver)"'
$(B)/kernel/initrd.o: $(B)/userland/drvloader $(B)/userland/fbserver
endif
endif

$(B)/userland/%: $(ENVDIR)/src/%.c userland/libchiffon.h include/uapi/chiffon_abi.h
	@mkdir -p $(dir $@)
	$(UCC) $(UCFLAGS) -o $@ $<

$(B)/userland/oom-supervise: userland/oom-supervise.c userland/libchiffon.h include/uapi/chiffon_abi.h
	@mkdir -p $(dir $@)
	$(UCC) $(UCFLAGS) -o $@ $<

$(B)/userland/oom-workload: tools/release/oom_workload.c userland/libchiffon.h include/uapi/chiffon_abi.h
	@mkdir -p $(dir $@)
	$(UCC) $(UCFLAGS) -o $@ $<

# milkOS also ships the standard loader CLI. Build the CLI and its embedded
# service from the same implementation so both speak the bootstrap protocol.
ifeq ($(ENV),milkos)
$(B)/userland/drvloader $(B)/userland/fbserver: $(B)/userland/%: env/demo/src/%.c userland/libchiffon.h include/uapi/chiffon_abi.h
	@mkdir -p $(dir $@)
	$(UCC) $(UCFLAGS) -o $@ $<
endif

$(B)/userland/vm-probe: tools/release/vm_probe.c userland/libchiffon.h include/uapi/chiffon_abi.h
	@mkdir -p $(dir $@)
	$(UCC) $(UCFLAGS) -o $@ $<

$(B)/userland/clock-probe: tools/release/clock_probe.c userland/libchiffon.h include/uapi/chiffon_abi.h
	@mkdir -p $(dir $@)
	$(UCC) $(UCFLAGS) -o $@ $<

$(B)/userland/hid-probe: tools/release/hid_probe.c include/drivers/hid_keyboard.h userland/libchiffon.h include/uapi/chiffon_abi.h
	@mkdir -p $(dir $@)
	$(UCC) $(UCFLAGS) -o $@ $<

# root filesystem tree = env rootfs/ overlay + compiled programs (+ optional env/<ENV>/build.sh hook)
ifneq ($(filter $(ENV),busybox milkos2),)
export BUSYBOX OPENSSL_BIN CA_CERTS DEVICE
$(B)/busybox-inputs.stamp: FORCE
	@mkdir -p $(B)
	@printf '%s\n' "$$BUSYBOX" "$$OPENSSL_BIN" "$$CA_CERTS" > $@.new
	@cmp -s $@.new $@ && rm -f $@.new || mv $@.new $@
$(B)/rootfs.stamp: tools/rootfs-https.sh $(B)/busybox-inputs.stamp $(wildcard $(BUSYBOX) $(OPENSSL_BIN) $(CA_CERTS))
endif
ifeq ($(ENV),milkos2)
$(B)/musl-loader.stamp: FORCE
	@mkdir -p $(B)
	@printf '%s\n' "$$MUSL_LIBC" "$$MUSL" > $@.new
	@cmp -s $@.new $@ && rm -f $@.new || mv $@.new $@
$(B)/rootfs.stamp: $(B)/musl-loader.stamp $(if $(MUSL_LIBC),$(MUSL_LIBC),$(if $(MUSL),$(MUSL)/lib/libc.so))
ifeq ($(CHIFFON_X11),1)
$(B)/rootfs.stamp: tools/x11/stage.py tools/x11/fbdev.conf tools/x11/image-viewer.sh userland/xinput-bridge.c
ifeq ($(wildcard $(B)/rootfs/usr/bin/startx),)
$(B)/rootfs.stamp: FORCE
endif
endif
endif
ifeq ($(ENV),busybox)
$(B)/rootfs.stamp: tools/populate-busybox.sh
endif
$(B)/rootfs.stamp: $(USER_BIN) $(ENV_FILES) tools/mkrootfs.sh
	sh tools/mkrootfs.sh "$(ENVDIR)" "$(B)/rootfs" "$(B)/userland" "$(ARCH)" "$(CROSS)"
	@touch $@

# the kernel always embeds an initramfs; it is empty unless FS=initramfs
# rebuilt automatically when FS/SIZE/MBR/ARCH/DEVICE change
$(B)/config.stamp: FORCE
	@mkdir -p $(B); echo "$(ARCH) $(DEVICE) $(FS) $(SIZE) $(MBR)" > $@.new; if cmp -s $@.new $@; then rm -f $@.new; else mv $@.new $@; fi
FORCE:
$(B)/initramfs.cpio: $(B)/rootfs.stamp $(B)/config.stamp
	@mkdir -p $(B)/empty
	$(MKCPIO) $(if $(filter initramfs,$(FS)),$(B)/rootfs,$(B)/empty) $@.tmp
	@cmp -s $@.tmp $@ && rm -f $@.tmp || mv $@.tmp $@
$(DISKIMG): $(B)/rootfs.stamp $(B)/config.stamp
	PERSIST_KB=$(PERSIST_KB) MKCPIO="$(MKCPIO)" sh tools/mkimage.sh -r "$(B)/rootfs" -o "$@" -f "$(FS)" -l "$(ENV)" $(if $(SIZE),-s $(SIZE)) $(if $(MBR),-p)

run: all
	@$(if $(QEMU_CMD),,$(error Board '$(DEVICE)' has no QEMU_CMD in $(BOARD_DIR)/board.mk; run the kernel image on your hardware))
	$(QEMU_CMD) $(if $(CMDLINE),-append "$(CMDLINE)")

# same machine with a graphical window: framebuffer console + PS/2 keyboard (serial stays on this terminal)
run-gfx: all
	@$(if $(QEMU_GFX_CMD),,$(error Board '$(DEVICE)' has no QEMU_GFX_CMD in $(BOARD_DIR)/board.mk))
	$(QEMU_GFX_CMD) $(if $(CMDLINE),-append "$(CMDLINE)")

# milkOS 2 carries its root filesystem as a separate Multiboot module inside
# the ISO; its kernel initramfs stays empty. Other ISOs use their initramfs.
iso:
	@if [ "$(ARCH)" != "x86_64" ] && [ "$(ARCH)" != "x86" ]; then echo "error: ISO boot is currently supported only for x86 targets" >&2; exit 2; fi
	@$(MAKE) --no-print-directory ENV=$(ENV) ARCH=$(ARCH) DEVICE=$(DEVICE) FS=$(if $(filter milkos2,$(ENV)),ext4,initramfs) BUILD=$(BUILD) iso-image

ifeq ($(ENV),milkos2)
$(B)/iso-root.ext4: $(B)/rootfs.stamp tools/mkimage.sh
	@test -f "$(B)/rootfs/etc/chiffon.ini" && test -e "$(B)/rootfs/bin/sh" || { echo "error: milkOS 2 rootfs lacks /etc/chiffon.ini or /bin/sh" >&2; exit 1; }
	@used=$$(du -sk "$(B)/rootfs" | cut -f1); size=$$(( (used * 5 / 4 + 16384 + 1023) / 1024 )); \
	  PERSIST_KB=0 sh tools/mkimage.sh -r "$(B)/rootfs" -o "$@" -f ext4 -l "$(ENV)" -s "$${size}M"
endif
$(ISO): $(KERNEL) $(B)/config.stamp tools/mkiso.sh $(if $(filter milkos2,$(ENV)),$(B)/iso-root.ext4)
	sh tools/mkiso.sh "$(B)/chiffon.elf" "$@" "$(ARCH)" "$(if $(filter milkos2,$(ENV)),module,$(if $(filter initramfs,$(FS)),initramfs,auto))" $(if $(filter milkos2,$(ENV)),"$(B)/iso-root.ext4")

iso-image: $(ISO)

new-env:
	@test -n "$(NAME)" || { echo "Usage: make new-env NAME=<name>"; exit 1; }
	@test ! -e env/$(NAME) || { echo "env/$(NAME) already exists"; exit 1; }
	cp -R env/demo env/$(NAME)
	@echo ""
	@echo "Created env/$(NAME) from the sample template."
	@echo " env/$(NAME)/chiffon.conf: edit this file to configure the environment (ARCH, DEVICE, FS, SIZE, MBR, CMDLINE)"
	@echo "  env/$(NAME)/src/*.c            your programs (src/init.c -> /sbin/init), see userland/libchiffon.h"
	@echo "  env/$(NAME)/rootfs/            your root filesystem overlay (files copied into the disk image, chiffon.ini picks the init)"
	@echo "Build and test: make ENV=$(NAME) run"
new-device:
	@test -n "$(DEVICE)" || { echo "Usage: make new-device DEVICE=<name>"; exit 1; }
	@test -d env/$(ENV) || { echo "no env/$(ENV): make new-env NAME=$(ENV) first"; exit 1; }
	@test ! -e env/$(ENV)/device/$(DEVICE) || { echo "env/$(ENV)/device/$(DEVICE) already exists"; exit 1; }
	@test -d device/$(if $(wildcard device/$(ARCH)/$(or $(BASE),qemu)),$(ARCH),$(BOARD_ARCH))/$(or $(BASE),qemu) || { echo "no built-in board device for $(ARCH)/$(or $(BASE),qemu)"; exit 1; }
	mkdir -p env/$(ENV)/device
	cp -R device/$(if $(wildcard device/$(ARCH)/$(or $(BASE),qemu)),$(ARCH),$(BOARD_ARCH))/$(or $(BASE),qemu) env/$(ENV)/device/$(DEVICE)
	@sed -i 's|^DEVICE=.*|DEVICE=$(DEVICE)|; s|^ARCH=.*|ARCH=$(ARCH)|' env/$(ENV)/chiffon.conf
	@echo "Created env/$(ENV)/device/$(DEVICE)"
# Raspberry Pi with no SD card: stage kernel8.img + config.txt + firmware for rpiboot.
#   make ENV=rpi bootdir FIRMWARE=/path/to/raspberrypi-firmware/boot
FIRMWARE ?=
bootdir: all
	sh tools/rpi-stage.sh "$(KERNEL)" "$(BOARD_DIR)" "$(FIRMWARE)" "$(B)/boot"
clean:
	@rm -rf $(BUILD)
help:
	@echo "Chiffon - a small Unix-like hybrid kernel + OS (c) 2026 zeankun"
	@echo ""
	@echo "- make [ENV=demo] [JOBS=8] : build the kernel and disk image in parallel (default: 8 jobs)"
	@echo "  Override parallelism with JOBS=N or make -jN"
	@echo "- make new-env NAME=<name> : create a new environment with the given name"
	@echo "- make new-device DEVICE=<name> : create a new device for the current environment"
	@echo "- make run [ENV=demo] : run the kernel in QEMU on the serial console (if supported by the board)"
	@echo "- make run-gfx [ENV=demo] : run the kernel in QEMU with a window (framebuffer console + keyboard)"
	@echo "- make iso [ENV=demo] : build a self-contained x86 BIOS El Torito ISO for ARCH=x86 or x86_64 (requires GRUB tools)"
	@echo "- make bootdir [ENV=rpi] FIRMWARE=<dir> : stage a Raspberry Pi boot directory for rpiboot"
	@echo "- make ENV=tiny run : 1 MiB profile (PROFILE=tiny, MEM=1), see env/tiny"
	@echo "- make clean : remove all build artifacts"
	@echo ""
	@echo "Environment configuration: env/<ENV>/chiffon.conf"
-include $(OBJ:.o=.d)

.PHONY: all run run-gfx iso iso-image new-env new-device bootdir clean help FORCE

# Desktop programs use the target musl toolchain and its shared X11 libraries.
MUSL_CC ?= musl-gcc
X11_SYSROOT ?=
X11_FLAGS = $(if $(X11_SYSROOT),-I$(X11_SYSROOT)/usr/include -L$(X11_SYSROOT)/usr/lib -Wl$(comma)-rpath-link=$(X11_SYSROOT)/usr/lib)
ifeq ($(ENV),milkos2)
  X11_BRIDGE_OUT ?= build/milkos2/x86_64-qemu/userland/xinput-bridge
endif
comma := ,
.PHONY: xinput-bridge
xinput-bridge: $(B)/userland/xinput-bridge
	@if [ -n "$(X11_BRIDGE_OUT)" ] && [ "$(abspath $<)" != "$(abspath $(X11_BRIDGE_OUT))" ]; then mkdir -p $(dir $(X11_BRIDGE_OUT)); cp $< $(X11_BRIDGE_OUT); fi
$(B)/userland/xinput-bridge: userland/xinput-bridge.c include/uapi/chiffon_abi.h
	@mkdir -p $(dir $@)
	$(MUSL_CC) -O2 -Wall -Wextra -Iinclude $(X11_FLAGS) -o $@ $< -lXtst -lX11
