# easyOS - a bootable Linux you can read end to end
#
#   make            fetch, build, package, boot image
#   make run        boot it in qemu (uefi)
#   make clean

ROOT    := $(shell pwd)
BUILD   := $(ROOT)/build
ZIG     ?= $(shell command -v zig 2>/dev/null || python3 -c "import ziglang,os;print(os.path.join(os.path.dirname(ziglang.__file__),'zig'))" 2>/dev/null)
TARGET  := x86_64-linux-musl
CFLAGS  := -target $(TARGET) -O2 -static -Wall -Wextra -Wno-unused-parameter
QEMU    ?= $(shell command -v qemu-system-x86_64 2>/dev/null)

all: fetch apps rootfs initramfs image

# ---------------------------------------------------------------- userland
fetch:
	@sh scripts/build.sh fetch

rootfs: apps
	@sh scripts/build.sh rootfs

initramfs:
	@sh scripts/build.sh initramfs

# -------------------------------------------------------------------- apps
apps: $(BUILD)/bin/easyde $(BUILD)/bin/easyde-x $(BUILD)/bin/easytui $(BUILD)/bin/easyboot

$(BUILD)/bin:
	@mkdir -p $@

$(BUILD)/bin/easyde: src/gui/easyde.c src/gui/font8x16.h | $(BUILD)/bin
	@echo "  CC  gui/easyde"
	@$(ZIG) cc $(CFLAGS) -o $@ src/gui/easyde.c

X11SYS  := $(ROOT)/.cache/sysroot

$(BUILD)/bin/easyde-x: src/gui/easyde.c src/gui/font8x16.h | $(BUILD)/bin
	@echo "  CC  gui/easyde (x11)"
	@$(ZIG) cc -target $(TARGET) -O2 -Wall -Wextra -Wno-unused-parameter \
		-DUSE_X11 -I$(X11SYS)/usr/include -L$(X11SYS)/usr/lib \
		-o $@ src/gui/easyde.c -lX11

$(BUILD)/bin/easyboot: src/boot/easyboot.c src/gui/font8x16.h | $(BUILD)/bin
	@echo "  CC  boot/easyboot"
	@$(ZIG) cc -target $(TARGET) -O2 -Wall -Wextra -Wno-unused-parameter \
		-I$(X11SYS)/usr/include -L$(X11SYS)/usr/lib -Isrc/gui \
		-o $@ src/boot/easyboot.c -lX11

$(BUILD)/bin/easytui: src/tui/tui.c | $(BUILD)/bin
	@echo "  CC  tui/easytui"
	@$(ZIG) cc $(CFLAGS) -o $@ src/tui/tui.c

x11sys:
	@sh scripts/mkx11sysroot.sh

font:
	@python3 scripts/mkfont.py 14

# ------------------------------------------------------------------ images
image: initramfs
	@sh scripts/mkimage.sh

iso: initramfs
	@python3 scripts/mkiso.py

# --------------------------------------------------------------------- utm
utm: image
	@echo "  IMG build/easyos.qcow2 (for UTM)"
	@qemu-img convert -O qcow2 $(BUILD)/easyos-usb.img $(BUILD)/easyos.qcow2
	@ls -lh $(BUILD)/easyos.qcow2

# --------------------------------------------------------------------- run
run: initramfs
	@sh scripts/run.sh

clean:
	@rm -rf $(BUILD)/rootfs $(BUILD)/esp $(BUILD)/mnt $(BUILD)/bin \
	        $(BUILD)/*.cpio.gz $(BUILD)/*.img $(BUILD)/*.iso $(BUILD)/vmlinuz
	@echo "  cleaned build/ (downloads kept in .cache/)"

distclean: clean
	@rm -rf .cache

.PHONY: all fetch rootfs initramfs apps image iso utm run clean distclean font x11sys
