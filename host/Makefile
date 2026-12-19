# Linux builds of the portable code:
#   iscsi-cli         protocol test tool for the core (no Amiga parts)
#   iscsimount        the iSCSIMount command line (src/tool/cli.c)
#   iscsimount-gui    the iSCSIMount window (src/tool/gui.c on the
#                     Intuition/GadTools layer over SDL2 in gui/); with
#                     arguments it is the command line. Needs libsdl2-dev.
CC ?= cc
CFLAGS = -O2 -g -Wall -Wextra -Wno-unused-parameter -I../src/core -I.

CORE = ../src/core/isc_session.c ../src/core/isc_scsi.c ../src/core/isc_conf.c \
       ../src/core/isc_util.c ../src/core/isc_md5.c

all: iscsi-cli iscsimount

iscsi-cli: iscsi_cli.c net_posix.c net_posix.h $(CORE) $(wildcard ../src/core/*.h)
	$(CC) $(CFLAGS) -o $@ iscsi_cli.c net_posix.c $(CORE)

STRINGS_H = ../src/tool/iscsimount_strings.h
$(STRINGS_H): ../catalogs/iSCSIMount.cd ../support/gencat.py
	python3 ../support/gencat.py header ../catalogs/iSCSIMount.cd $(STRINGS_H)

TOOL = ../src/tool/tool.c ../src/tool/rdb.c ../src/tool/cli.c ../src/tool/build.c
HOSTCOMMON = plat_host.c net_posix.c amiga_shim.c host_rdargs.c host_locale.c
TFLAGS = -O2 -g -Wall -Wno-pointer-sign -Wno-format -Wno-format-security -Wno-stringop-truncation \
         -Wno-unused-function -Wno-builtin-declaration-mismatch \
         -DISCSI_HOST=1 -I gui -I gui/inc -I ../src/tool -I ../src/core -I .
THDRS = $(wildcard ../src/tool/*.h) $(wildcard ../src/core/*.h) $(wildcard gui/*.h) $(STRINGS_H)

iscsimount: $(TOOL) $(HOSTCOMMON) host_main.c $(CORE) $(THDRS)
	$(CC) $(TFLAGS) -o $@ $(TOOL) $(HOSTCOMMON) host_main.c $(CORE)

GSRCS  = $(TOOL) ../src/tool/gui.c $(HOSTCOMMON) $(CORE) \
         gui/host_gui.c gui/host_gadtools.c gui/host_req.c gui/host_guimain.c
SDL_CFLAGS := $(shell sdl2-config --cflags 2>/dev/null)
SDL_LIBS   := $(shell sdl2-config --libs 2>/dev/null)
GOBJ   = gobj
GOBJS  = $(addprefix $(GOBJ)/,$(notdir $(GSRCS:.c=.o)))
GFLAGS = $(TFLAGS) -DISCSI_HOST_GUI=1 -Werror=pointer-to-int-cast -Werror=int-to-pointer-cast $(SDL_CFLAGS)
vpath %.c ../src/tool ../src/core gui .

gui: iscsimount-gui
iscsimount-gui: $(GOBJS)
	$(CC) -o $@ $(GOBJS) $(SDL_LIBS)
$(GOBJ)/%.o: %.c $(THDRS) | $(GOBJ)
	@echo "  CC $<"; $(CC) $(GFLAGS) -c -o $@ $<
$(GOBJ):
	mkdir -p $(GOBJ)

clean:
	rm -f iscsi-cli iscsimount iscsimount-gui
	rm -rf $(GOBJ)

.PHONY: all gui clean
