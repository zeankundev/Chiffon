# QEMU's 32-bit PC target uses the same legacy devices and shared x86 drivers.
MEM ?= 256
QEMU_CMD = qemu-system-i386 -m $(MEM) -cpu qemu32,+pae,+nx,+fxsr,+sse -boot d -cdrom $(ISO) -nographic -no-reboot $(DISKARGS) -smp 1
QEMU_GFX_CMD = qemu-system-i386 -m $(MEM) -cpu qemu32,+pae,+nx,+fxsr,+sse -boot d -cdrom $(ISO) -vga std -serial stdio -no-reboot $(DISKARGS) -smp 1
DISKARGS_FMT = -drive file=$(DISK),format=raw,if=ide
