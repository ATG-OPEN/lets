# PC build of the kernel (demo + tests). The MCU build uses your MPLAB X / XC16 project: add the
# kernel, vfs and lib sources to it (see docs/porting.md).
#
#   make          the host demos: build/lets-demo (a shell on your terminal, VFS_NO_TFS) and
#                 build/lets-vfs-demo (the same with file systems)
#   make test     every host test
#   make format   applies the code style (clang-format)
#   make docs     API reference (Doxygen) in build/docs/html

CC      ?= cc
WARN    = -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare
CFLAGS  ?= -std=gnu11 -O1 -g $(WARN)
SAN     = -fsanitize=address,undefined
PRELUDE = -include port/host/prelude.h -Iinclude

# the kernel, its shell and vfs without tfs (VFS_NO_TFS, as on a small MCU) ...
KERNEL  = kernel/task.c kernel/clock.c kernel/alloc.c lib/args.c $(wildcard bin/*.c) \
          vfs/node.c vfs/vfs.c vfs/posix.c vfs/tmp.c vfs/proc.c vfs/sys.c vfs/onefs.c
NOFS    = -DVFS_NO_TFS

# ... and with tfs and the memory drivers
VFS     = $(KERNEL) vfs/tfs.c vfs/tfsvfs.c $(filter-out vfs/dev/flash24.c,$(wildcard vfs/dev/*.c))

all: build/lets-demo build/lets-vfs-demo

build:
	mkdir -p build

build/host_tty.o: port/host/host_tty.c port/host/host_tty.h | build
	$(CC) $(CFLAGS) -c $< -o $@

build/lets-demo: examples/host/main.c $(KERNEL) build/host_tty.o | build
	$(CC) $(CFLAGS) $(NOFS) $(PRELUDE) examples/host/main.c $(KERNEL) build/host_tty.o -o $@

build/lets-vfs-demo: examples/host/vfs_main.c $(VFS) build/host_tty.o | build
	$(CC) $(CFLAGS) $(PRELUDE) examples/host/vfs_main.c $(VFS) build/host_tty.o -o $@

# flash24 is the PIC24FJ's own flash: on a PC only the test, which emulates it
build/test_vfs: tests/test_vfs.c $(VFS) vfs/dev/flash24.c | build
	$(CC) $(CFLAGS) $(SAN) $(PRELUDE) -DVFS_HELP_FILE='"/mnt/ee/help.txt"' tests/test_vfs.c $(VFS) vfs/dev/flash24.c -o $@

build/test_kernel: tests/test_kernel.c $(KERNEL) | build
	$(CC) $(CFLAGS) $(NOFS) $(SAN) $(PRELUDE) tests/test_kernel.c $(KERNEL) -o $@

# LETS_STORAGE(): the project's own sizes in main.c, no size flags
build/test_storage: tests/test_storage.c $(KERNEL) | build
	$(CC) $(CFLAGS) $(NOFS) $(SAN) $(PRELUDE) tests/test_storage.c $(KERNEL) -o $@

build/test_sleep: tests/test_sleep.c $(KERNEL) | build
	$(CC) $(CFLAGS) $(NOFS) $(SAN) $(PRELUDE) tests/test_sleep.c $(KERNEL) -o $@

# the POSIX line: /proc, kill(), reboot(), top; handles closed with their task, LETS_IOC_GIVE
build/test_proc: tests/test_proc.c $(KERNEL) | build
	$(CC) $(CFLAGS) $(NOFS) $(SAN) $(PRELUDE) tests/test_proc.c $(KERNEL) -o $@

# the scheduler's watchdog (LETS_WDT) on a fake clock and a fake watchdog
build/test_wdt: tests/test_wdt.c $(KERNEL) | build
	$(CC) $(CFLAGS) $(NOFS) $(SAN) $(PRELUDE) -DLETS_WDT=1 tests/test_wdt.c $(KERNEL) -o $@

build/as_test: argscript/test/as_test.c argscript/test/as_prelude.h argscript/argscript.c argscript/argscript.h lib/args.c | build
	$(CC) -std=c99 $(WARN) $(SAN) -include argscript/test/as_prelude.h -Iinclude argscript/test/as_test.c \
	    argscript/argscript.c lib/args.c -o $@

# optional: ArgScript's message port on the real router files (router-fs's LETS driver and a drn
# router): make as-rfs RFS=../router-fs (the router from RFS/../drn2 and RFS/../drn-router)
RFS        ?=
DRN        ?= $(RFS)/../drn2
DRN_ROUTER ?= $(RFS)/../drn-router

build/as_rfs_test: argscript/test/as_rfs_test.c argscript/argscript.c argscript/argscript.h $(KERNEL) build/host_tty.o | build
	@test -n "$(RFS)" || { echo "as-rfs: give RFS=../router-fs"; exit 1; }
	mkdir -p build/rfs
	$(CC) -std=gnu11 -O1 -g $(SAN) -DDRN_ROUTER_NO_MALLOC -I$(DRN_ROUTER)/include -I$(DRN)/include \
	    -c $(DRN_ROUTER)/src/drn-router.c -o build/rfs/drn-router.o
	$(CC) -std=gnu11 -O1 -g $(SAN) -I$(DRN)/include -c $(DRN)/src/drn.c -o build/rfs/drn.o
	$(CC) -std=gnu11 -O1 -g $(SAN) -I$(DRN)/include -c $(DRN)/src/drn-queue.c -o build/rfs/drn-queue.o
	$(CC) $(CFLAGS) $(NOFS) $(SAN) $(PRELUDE) -I. -DRFS_NO_MALLOC -I$(RFS)/core -I$(RFS)/lets -I$(DRN_ROUTER)/include \
	    argscript/test/as_rfs_test.c argscript/argscript.c $(KERNEL) $(RFS)/core/rfs.c $(RFS)/lets/rfs-lets.c \
	    build/host_tty.o build/rfs/drn-router.o build/rfs/drn.o build/rfs/drn-queue.o -o $@

as-rfs: build/as_rfs_test
	./build/as_rfs_test

.PHONY: as-rfs

# the nRF52 tty with EasyDMA, on registers the test plays (tests/nrf52/nrf.h)
build/test_nrf52: tests/test_nrf52.c tests/nrf52/nrf.h port/nrf52/nrf52.c port/nrf52/nrf52.h | build
	$(CC) $(CFLAGS) -Wno-pointer-to-int-cast $(SAN) -DNRF52_TTY_RX_PPI=3 -Itests/nrf52 tests/test_nrf52.c \
	    port/nrf52/nrf52.c -o $@

# DPX auto direction (opt/tty_dpx.h) on a cable model
build/test_tty_dpx: tests/test_tty_dpx.c opt/tty_dpx.h | build
	$(CC) $(CFLAGS) $(SAN) tests/test_tty_dpx.c -o $@

# the PIC24 tty on registers the test plays (tests/pic24/xc.h); a thread plays the interrupts
build/test_tty: tests/test_tty.c tests/pic24/xc.h port/pic24/tty.c opt/tty.h opt/tty_dpx.h | build
	$(CC) $(CFLAGS) $(SAN) -DTTY_PORTS=2 -Itests/pic24 tests/test_tty.c -lpthread -o $@

# the PIC24 clock guard on fake registers and a fake time (tests/pic24clk), with the kernel; and off
CLKG    = -DCLKGUARD_HOST_TEST -Itests/pic24clk
build/test_clkguard: tests/test_clkguard.c tests/pic24clk/xc.h port/pic24/clkguard.c port/pic24/clkguard.h $(KERNEL) | build
	$(CC) $(CFLAGS) $(NOFS) $(SAN) $(PRELUDE) $(CLKG) tests/test_clkguard.c $(KERNEL) -lm -o $@

build/test_clkguard_off: tests/test_clkguard.c tests/pic24clk/xc.h port/pic24/clkguard.c port/pic24/clkguard.h $(KERNEL) | build
	$(CC) $(CFLAGS) $(NOFS) $(SAN) $(PRELUDE) $(CLKG) -DTEST_OFF tests/test_clkguard.c $(KERNEL) -lm -o $@

# pins (opt/pin.c, opt/pinio.c) with a fake MCU port, the SPI node (vfs/dev/spidev.c), ArgScript's
# send / recv / take on them and on a stream node, on the kernel
PIN     = opt/pin.c opt/pinio.c vfs/dev/spidev.c argscript/argscript.c tests/pin/caps.c
build/test_pin: tests/test_pin.c $(PIN) opt/pin.h opt/gpa.h vfs/dev/spidev.h $(KERNEL) | build
	$(CC) $(CFLAGS) $(NOFS) $(SAN) $(PRELUDE) -DPIN_MAX=10 tests/test_pin.c $(PIN) $(KERNEL) -lm -o $@

# the I2C node (vfs/dev/i2cdev.c) on a fake bus, from C, its command and ArgScript send / recv / take
build/test_i2c: tests/test_i2c.c vfs/dev/i2cdev.c vfs/dev/i2cdev.h argscript/argscript.c $(KERNEL) | build
	$(CC) $(CFLAGS) $(NOFS) $(SAN) $(PRELUDE) tests/test_i2c.c vfs/dev/i2cdev.c argscript/argscript.c $(KERNEL) -lm -o $@

# /bin (LETS's commands) and /opt (programs from outside LETS), /dev/null, `rc FILE` (opt/rc.c)
build/test_binopt: tests/test_binopt.c opt/rc.c opt/rc.h $(KERNEL) | build
	$(CC) $(CFLAGS) $(NOFS) $(SAN) $(PRELUDE) tests/test_binopt.c opt/rc.c $(KERNEL) -o $@

# top -d S -n N: full screen on a link shell (netsh-like), Ctrl-C (0x03) and q stop it, no heap kept
build/test_top: tests/test_top.c $(KERNEL) | build
	$(CC) $(CFLAGS) $(NOFS) $(SAN) $(PRELUDE) tests/test_top.c $(KERNEL) -o $@

# the shell behind netsh (a port that takes what fits): too long lines, top -d's stops, the
# session's end (board findings 2026-12-02); a C program's port given to its task, kill of the session
build/test_netsh: tests/test_netsh.c argscript/argscript.c lib/app.c $(KERNEL) | build
	$(CC) $(CFLAGS) $(NOFS) $(SAN) $(PRELUDE) tests/test_netsh.c argscript/argscript.c lib/app.c $(KERNEL) -lm -o $@

# tester 2026-12-02: attacks on send / recv / take on stream nodes, sum8 / xor8 / msg, the SPI node
build/test_float_attack: tests/test_float_attack.c argscript/argscript.c $(KERNEL) | build
	$(CC) $(CFLAGS) $(NOFS) $(SAN) $(PRELUDE) -Wno-deprecated-declarations tests/test_float_attack.c argscript/argscript.c $(KERNEL) -lm -o $@

build/test_core_attack: tests/test_core_attack.c vfs/dev/spidev.c argscript/argscript.c $(KERNEL) | build
	$(CC) $(CFLAGS) $(NOFS) $(SAN) $(PRELUDE) tests/test_core_attack.c vfs/dev/spidev.c argscript/argscript.c $(KERNEL) -lm -o $@
# ft (opt/ft.c, lib/ft, lib/sha256) on the kernel and tfs: a tty over PC pipes and a fake DRN port;
# the shell keeps the password's HMAC key (SHELL_PASSWORD_HMAC), and once without it
FT      = opt/ft.c lib/ft.c lib/sha256.c lib/byte8.c lib/app.c
build/ft_pipe.o: tests/ft_pipe.c | build
	$(CC) $(CFLAGS) -c $< -o $@

build/test_ft: tests/test_ft.c $(VFS) $(FT) lib/ft.h lib/sha256.h build/ft_pipe.o | build
	$(CC) $(CFLAGS) $(SAN) $(PRELUDE) -DSHELL_PASSWORD_HMAC=1 tests/test_ft.c $(VFS) $(FT) build/ft_pipe.o -o $@

build/test_ft_attack: tests/test_ft_attack.c $(VFS) $(FT) lib/ft.h lib/sha256.h build/ft_pipe.o | build
	$(CC) $(CFLAGS) $(SAN) $(PRELUDE) -DSHELL_PASSWORD_HMAC=1 tests/test_ft_attack.c $(VFS) $(FT) build/ft_pipe.o -o $@

build/test_ft_nohmac: tests/test_ft.c $(VFS) $(FT) lib/ft.h lib/sha256.h build/ft_pipe.o | build
	$(CC) $(CFLAGS) $(SAN) $(PRELUDE) -DTEST_NO_HMAC tests/test_ft.c $(VFS) $(FT) build/ft_pipe.o -o $@
# firmware update (opt/fwup.c) on a model of a dual partition PIC24FJ: images, /dev/fw, the
# trial and its confirmation, a power loss in every flash operation
build/test_fwup: tests/test_fwup.c opt/fwup.c opt/fwup.h lib/sha256.c lib/sha256.h vfs/dev/flash24.c $(VFS) | build
	$(CC) $(CFLAGS) $(SAN) $(PRELUDE) tests/test_fwup.c opt/fwup.c lib/sha256.c vfs/dev/flash24.c $(VFS) -o $@

# the independent tester's attacks on the same model (segments past the partition, header fuzz,
# power loss in a second update, a stale /dev/fw, two writers)
build/test_fwup_attack: tests/test_fwup_attack.c tests/test_fwup.c opt/fwup.c opt/fwup.h lib/sha256.c lib/sha256.h vfs/dev/flash24.c $(VFS) | build
	$(CC) $(CFLAGS) -w $(SAN) $(PRELUDE) tests/test_fwup_attack.c opt/fwup.c lib/sha256.c vfs/dev/flash24.c $(VFS) -o $@

# ft into /dev/fw: an image streamed by ft (a device node: in place, no temporary file) and updated
build/test_ft_fw: tests/test_ft_fw.c tests/test_fwup.c opt/fwup.c opt/fwup.h vfs/dev/flash24.c $(VFS) $(FT) lib/ft.h lib/sha256.h | build
	$(CC) $(CFLAGS) $(SAN) $(PRELUDE) -DSHELL_PASSWORD_HMAC=1 tests/test_ft_fw.c opt/fwup.c vfs/dev/flash24.c $(VFS) $(FT) -o $@

# nn (opt/nn): plain words to a command on the kernel (/opt/nn, /dev/nn, nn -x) with the model
# opt/nn/train/nn.bin; nn-host and the answers the model must give (opt/nn/test/answers.sh)
NN      = opt/nn/nn.c opt/nn/lets.c opt/nn/act.c lib/app.c
build/test_nn: tests/test_nn.c $(NN) opt/nn/nn.h $(VFS) | build
	$(CC) $(CFLAGS) $(SAN) $(PRELUDE) -I. -DNN_WORDS='"/user/nn.words"' -DVFS_NODES='"/user/nodes"' -DVFS_NODES_FILE='"/user/nodes"' -DNN_MODEL_SRC='"opt/nn/train/nn.bin"' \
	    tests/test_nn.c $(NN) $(VFS) -lm -o $@
build/nn-host: opt/nn/nn.c opt/nn/nn.h opt/nn/host.c | build
	$(CC) -O2 -std=c99 -Wall -Wextra -Werror -pedantic -DNN_MALLOC=nn_host_malloc -o $@ opt/nn/nn.c opt/nn/host.c

LIBS    = $(wildcard lib/*.c) $(wildcard opt/*.c)

libs: | build
	for f in $(LIBS); do $(CC) $(CFLAGS) $(PRELUDE) -Werror -c $$f -o build/$$(basename $$f .c).o || exit 1; done

test: build/test_kernel build/test_storage build/test_sleep build/test_wdt build/test_proc build/test_vfs build/as_test build/test_nrf52 build/test_tty build/test_tty_dpx build/test_clkguard build/test_clkguard_off build/test_pin build/test_i2c build/test_binopt build/test_top build/test_netsh build/test_core_attack build/test_ft build/test_ft_nohmac build/test_ft_attack build/test_fwup build/test_fwup_attack build/test_ft_fw build/test_float_attack build/test_nn build/nn-host libs
	./build/test_kernel
	./build/test_storage
	./build/test_sleep
	./build/test_wdt
	./build/test_proc
	./build/test_vfs
	./build/as_test
	./build/test_nrf52
	./build/test_tty
	./build/test_tty_dpx
	./build/test_clkguard
	./build/test_clkguard_off
	./build/test_pin
	./build/test_i2c
	./build/test_binopt
	./build/test_top
	./build/test_netsh
	./build/test_core_attack
	./build/test_ft
	./build/test_ft_nohmac
	./build/test_ft_attack
	./build/test_fwup
	./build/test_fwup_attack
	./build/test_ft_fw
	./build/test_float_attack
	./build/test_nn
	sh opt/nn/test/answers.sh build/nn-host opt/nn/train/nn.bin
	$(CC) $(CFLAGS) $(PRELUDE) -Werror -fsyntax-only -DTTY_PORTS=2 -DTTY_DPX_AUTO=0 -Itests/pic24 port/pic24/tty.c
	$(CC) $(CFLAGS) -Werror -fsyntax-only -Itests/pic24i2c port/pic24/i2c1.c
	for f in $(KERNEL); do $(CC) $(CFLAGS) $(NOFS) $(PRELUDE) -Werror -fsyntax-only -DVFS_PROC=0 -DVFS_POLL=0 -DBIN_DATE=0 -DBIN_TOP=0 -DBIN_FILES=0 $$f || exit 1; done
	$(MAKE) -C lib/test

SOURCES = $(shell git ls-files '*.c' '*.h' 2>/dev/null)

format:
	clang-format -i $(SOURCES)

docs: | build
	doxygen Doxyfile

clean:
	rm -rf build
	for f in $(KERNEL); do $(CC) $(CFLAGS) $(NOFS) $(PRELUDE) -Werror -fsyntax-only -DVFS_PROC=0 -DVFS_POLL=0 $$f || exit 1; done
	$(MAKE) -C lib/test clean

.PHONY: all libs test format docs clean

# a program with standard headers only (tests/app/posix-app.c): XC16 patched by tools/xc16-install.sh,
# Cortex-M (newlib) with lets/include and the port's prelude
XC16_GCC ?= $(lastword $(sort $(wildcard /Applications/microchip/xc16/v*/bin/xc16-gcc /opt/microchip/xc16/v*/bin/xc16-gcc)))
app-check:
	@if [ -n "$(XC16_GCC)" ] && tools/xc16-install.sh --check >/dev/null; then \
		$(XC16_GCC) -mcpu=24FJ1024GA606 -omf=elf -O1 -Wall -Werror -c tests/app/posix-app.c -o build/posix-app-xc16.o && echo "app-check: XC16 ok"; \
	else echo "app-check: XC16 not found or not patched (tools/xc16-install.sh): skipped"; fi
	@if command -v arm-none-eabi-gcc >/dev/null; then \
		arm-none-eabi-gcc -mcpu=cortex-m33 -mthumb -Os -Wall -Werror -include port/cortex-m/prelude.h -Iinclude \
			-c tests/app/posix-app.c -o build/posix-app-arm.o && echo "app-check: Cortex-M ok"; \
	else echo "app-check: arm-none-eabi-gcc not found: skipped"; fi
.PHONY: app-check

