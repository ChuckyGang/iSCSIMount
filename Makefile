# iSCSI for AmigaOS 3.x (68030+)
#
#   make              out/iSCSIMount (+ icon), with iscsi.device built in;
#                     out/iscsi.device on its own as well
#                     out/iSCSIStartup (+ icon), the commodity for WBStartup
#   make aminet       out/aminet/iSCSIMount.lha + .readme, ready to upload
#   make linux        host/iscsi-cli + host/iscsimount (Linux builds, for the tests)
#   make test         protocol + iSCSIMount tests on Linux against test/target.py
#   make BARTMAN=/path/to/bartmanabyss.amiga-debug-x.y.z/bin/linux

BARTMAN ?= $(lastword $(sort $(wildcard $(HOME)/.vscode/extensions/bartmanabyss.amiga-debug-*/bin/linux)))

CC       := $(BARTMAN)/opt/bin/m68k-amiga-elf-gcc
AS       := $(BARTMAN)/opt/bin/m68k-amiga-elf-as
OBJDUMP  := $(BARTMAN)/opt/bin/m68k-amiga-elf-objdump
ELF2HUNK := $(BARTMAN)/elf2hunk
SDKDIR   := $(BARTMAN)/opt/m68k-amiga-elf/sys-include

device = out/iscsi.device
program = out/iSCSIMount
startup = out/iSCSIStartup

# 68020 code without the 64-bit mul/div the 68060 lacks in hardware.
# -fno-tree-loop-distribute-patterns: keep gcc from turning the libc
# stand-in loops into calls to themselves.
CCFLAGS = -g -MP -MMD -m68020-60 -O2 -nostdlib \
          -Wall -Wextra -Wno-unused-function -Wno-volatile-register-var \
          -Wno-pointer-sign \
          -DNO_INLINE_STDARG -DISC_AMIGA \
          -fomit-frame-pointer -fno-tree-loop-distribute-patterns -fno-builtin \
          -fno-exceptions -ffunction-sections -fdata-sections \
          -Isrc/core -Isrc/amiga -I$(SDKDIR)

ASFLAGS = -mcpu=68020 -g --register-prefix-optional -I$(SDKDIR)

DEVICE_LDFLAGS = -Wl,--emit-relocs,--gc-sections,--undefined=RomTag,-Ttext=0,-Map=$(device).map

$(shell mkdir -p obj/core obj/amiga obj/tool out)

core_c    := $(wildcard src/core/*.c)
core_obj  := $(patsubst src/%.c,obj/%.o,$(core_c))
dev_c     := src/amiga/device.c src/amiga/net_amiga.c src/amiga/amiga_libc.c
dev_obj   := $(patsubst src/%.c,obj/%.o,$(dev_c))
# dev_a_support.o first: the Resident tag must be in the first hunk.
device_objects := obj/dev_a_support.o $(dev_obj) $(core_obj)

# iSCSIMount: the window + command line, with the device embedded.
TOOLFLAGS = $(CCFLAGS) -Isrc/tool
tool_c    := src/tool/main.c src/tool/cli.c src/tool/gui.c src/tool/tool.c src/tool/rdb.c \
             src/tool/plat_amiga.c src/tool/locale_support.c src/tool/build.c
tool_obj  := $(patsubst src/%.c,obj/%.o,$(tool_c)) obj/amiga/net_amiga.o
program_objects := obj/gcc8_c_support.o obj/gcc8_a_support.o $(tool_obj) $(core_obj) obj/devblob.o
PROGRAM_LDFLAGS = -Wl,--emit-relocs,--gc-sections,-Ttext=0,-Map=$(basename $@).map
# iSCSIStartup: the same mounting code without window and command line.
startup_c := src/tool/startup.c
startup_obj := $(patsubst src/%.c,obj/%.o,$(startup_c))
startup_objects := obj/gcc8_c_support.o obj/gcc8_a_support.o $(startup_obj) \
             obj/tool/tool.o obj/tool/rdb.o obj/tool/plat_amiga.o obj/tool/locale_support.o \
             obj/amiga/net_amiga.o $(core_obj) obj/devblob.o
STRINGS_H = src/tool/iscsimount_strings.h

.PHONY: all clean linux test FORCE icon catalog catalog-template catalog-update catalog-check \
        lha aminet

all: $(device) $(program) $(program).info $(startup) $(startup).info

$(STRINGS_H): catalogs/iSCSIMount.cd support/gencat.py
	python3 support/gencat.py header catalogs/iSCSIMount.cd $(STRINGS_H)

# Translations, see catalogs/README.txt:  make catalog-template LANG=deutsch
LANG ?= deutsch
CD = catalogs/iSCSIMount.cd
catalog-template:
	@python3 support/gencat.py ct $(CD) catalogs/$(LANG).ct $(LANG)
catalog-update:
	@python3 support/gencat.py update $(CD) catalogs/$(LANG).ct catalogs/$(LANG).ct.new
	@mv catalogs/$(LANG).ct.new catalogs/$(LANG).ct
catalog-check:
	@python3 support/gencat.py check $(CD) catalogs/$(LANG).ct
catalog:
	@mkdir -p catalogs/$(LANG)
	@python3 support/gencat.py catalog $(CD) catalogs/$(LANG).ct catalogs/$(LANG)/iSCSIMount.catalog

obj/tool/%.o: src/tool/%.c $(STRINGS_H)
	$(info Compiling $<)
	@$(CC) $(TOOLFLAGS) -c -o $@ $<

# build.o carries __DATE__/__TIME__: rebuild every time.
obj/tool/build.o: FORCE
FORCE:

obj/devblob.c: $(device) support/bin2c.py
	@python3 support/bin2c.py $(device) $@ iscsi_device_bin
obj/devblob.o: obj/devblob.c
	$(info Embedding $(device))
	@$(CC) $(CCFLAGS) -c -o $@ $<

obj/gcc8_c_support.o: support/gcc8_c_support.c
	$(info Compiling $<)
	@$(CC) $(CCFLAGS) -Isupport -c -o $@ $<
obj/gcc8_a_support.o: support/gcc8_a_support.s
	$(info Assembling $<)
	@$(AS) $(ASFLAGS) -o $@ $<

$(program): $(program).elf
	$(info Elf2Hunk $@)
	@$(ELF2HUNK) $(program).elf $(program)

$(program).elf: $(program_objects)
	$(info Linking $@)
	@$(CC) $(TOOLFLAGS) $(PROGRAM_LDFLAGS) -Wl,--undefined=iscsimount_ver $(program_objects) -o $@
	@$(OBJDUMP) --disassemble --no-show-raw-ins --visualize-jumps -S $@ >$(program).s

$(startup): $(startup).elf
	$(info Elf2Hunk $@)
	@$(ELF2HUNK) $(startup).elf $(startup)

$(startup).elf: $(startup_objects)
	$(info Linking $@)
	@$(CC) $(TOOLFLAGS) $(PROGRAM_LDFLAGS) -Wl,--undefined=iscsistartup_ver $(startup_objects) -o $@

icon: $(program).info $(startup).info
# DONOTWAIT: Workbench must not wait for a program in WBStartup to end.
$(startup).info: support/startup.png support/startup_sel.png support/make_icon.py
	$(info Icon $@)
	@python3 support/make_icon.py $@ --image startup --tooltypes DONOTWAIT
$(program).info: support/icon.png support/icon_sel.png support/make_icon.py
	$(info Icon $@)
	@python3 support/make_icon.py $@

# The archive, from what is in out/ (the release job has no compiler, so
# this does not build). Everybody's file list: change it here only.
LHA ?= out/iSCSIMount.lha
lha:
	@python3 support/gencat.py ct $(CD) obj/iSCSIMount.ct yourlanguage
	@python3 support/make_lha.py $(LHA) \
	    iSCSIMount/iSCSIMount:$(program) \
	    iSCSIMount/iSCSIMount.info:$(program).info \
	    iSCSIMount/iSCSIStartup:$(startup) \
	    iSCSIMount/iSCSIStartup.info:$(startup).info \
	    iSCSIMount/Devs/iscsi.device:$(device) \
	    iSCSIMount/README.md:README.md \
	    iSCSIMount/LICENSE:LICENSE \
	    iSCSIMount/Catalogs/iSCSIMount.cd:$(CD) \
	    iSCSIMount/Catalogs/iSCSIMount.ct:obj/iSCSIMount.ct \
	    iSCSIMount/Catalogs/README.txt:catalogs/README.txt \
	    iSCSIMount/support/gencat.py:support/gencat.py

# Both files for aminet.net/upload. The version comes from version.h.
aminet: all
	@mkdir -p out/aminet
	@$(MAKE) --no-print-directory lha LHA=out/aminet/iSCSIMount.lha
	@v=$$(sed -n 's/.*define ISCSIMOUNT_VERNUM *"\(.*\)".*/\1/p' src/tool/version.h); \
	  test -n "$$v" && sed "s/@VERSION@/$$v/" support/aminet/iSCSIMount.readme >out/aminet/iSCSIMount.readme

linux:
	$(MAKE) -C host

test: linux
	python3 test/run_tests.py
	python3 test/tool_tests.py

$(device): $(device).elf
	$(info Elf2Hunk $@)
	@$(ELF2HUNK) $(device).elf $(device)

$(device).elf: $(device_objects)
	$(info Linking $@)
	@$(CC) $(CCFLAGS) $(DEVICE_LDFLAGS) $(device_objects) -o $@
	@$(OBJDUMP) --disassemble --no-show-raw-ins --visualize-jumps -S $@ >$(device).s

obj/%.o: src/%.c
	$(info Compiling $<)
	@$(CC) $(CCFLAGS) -c -o $@ $<

obj/dev_a_support.o: support/dev_a_support.s
	$(info Assembling $<)
	@$(AS) $(ASFLAGS) -o $@ $<

clean:
	$(info Cleaning...)
	@rm -rf obj out
	@$(MAKE) -C host clean

-include $(core_obj:.o=.d) $(dev_obj:.o=.d) $(tool_obj:.o=.d) $(startup_obj:.o=.d)
