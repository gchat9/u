# Shared by tmux/ and xtmux/ (the X11 build): the same program, built from
# the same sources. Each directory's Makefile sets the variables below, then
# includes this; anything else it needs (flags, extra rules) it adds after.
#
#   TARGET       the binary, named after the directory
#   EXTRA_OBJS   objects beyond SRCS (xtmux: its X11 backend)
#   FREESTANDING set for the plain build: no C library, as mssh is (tmux/)
#
# SRCS is the one list of sources the two builds share. xtmux compiles them
# from ../tmux into its own directory, so each build's objects stay apart.

ifdef FREESTANDING
# The plain build: no C library, as mssh is (see _mk/mssh.mk, and _sys/_.h for
# the entry point).  Size is the point: -Os, one section per function and datum
# for --gc-sections, and no stack protector, unwind tables or frame pointer.
CC       := gcc
CFLAGS   = -Wall -Wextra -Wno-unused-result -Wno-attributes -g -Os -ffreestanding \
           -fno-stack-protector -fno-asynchronous-unwind-tables -fomit-frame-pointer \
           -ffunction-sections -fdata-sections
# ARM: the cortex-a15 has the 32-bit divide instruction (no libgcc helpers), as
# mssh's build assumes; 64-bit division has no instruction on any of them.
ifneq ($(shell $(CC) -dM -E - < /dev/null | egrep __arm__),)
    CFLAGS += -mcpu=cortex-a15 -mthumb
endif
LDSCRIPT := ../_sys/cleanup-re+rw.ld
LDFLAGS  = -static -nostdlib -fno-pic -fno-pie -no-pie \
           -Wl,-z,max-page-size=0x1000 -Wl,--build-id=none \
           -Wl,--gc-sections -Wl,-T,$(LDSCRIPT)
else
# The X11 build, which still links the C library (see xtmux/Makefile): -Os, one
# section per function and datum for --gc-sections, and no stack protector or
# unwind tables: nothing here unwinds, and .eh_frame alone was 7K of the binary.
CC      := diet gcc
CFLAGS  = -Wall -Wextra -Wno-unused-result -g -Os -ffunction-sections -fdata-sections \
          -fno-stack-protector -fno-asynchronous-unwind-tables \
          -D_XOPEN_SOURCE=700 -D_GNU_SOURCE
LDFLAGS = -static -Wl,--gc-sections
endif

# heap.c (in _lib) is the one heap of the program: see _lib/heap.h, HEAP_EXTERN.
SRCS ?= main.c pty.c vt.c render.c input.c status.c session.c fmt.c window.c heap.c
CFLAGS += -DHEAP_EXTERN

# vt.c is the shared VT parser, in _lib. (.c files only, as in xtmux/Makefile.)
vpath %.c ../_lib
OBJS = $(SRCS:.c=.o) $(EXTRA_OBJS)
DEPS = $(OBJS:.o=.d)

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(OBJS) $(LDFLAGS) -o $@

# -MMD: write a .d file listing header dependencies for this .o
# -MP:  add phony targets for each header so a deleted header doesn't
#       cause "No rule to make target" errors
%.o: %.c
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

# Pull in the generated dependency files (if they exist yet)
-include $(DEPS)

clean:
	rm -f $(OBJS) $(DEPS) $(TARGET)

.PHONY: all clean
