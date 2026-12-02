# xtty_demo: a minimal program that talks to its terminal through xtty, see
# ../_lib/xtty.h, and bell, the driver of test_bell.py.  Built like xtmux (no C
# library, see ../_mk/tmux.mk); vt.c allocates from the heap (heap.c).
# `make` builds both.

ifndef TARGET
all clean:
	$(MAKE) TARGET=xtty_demo MAIN=xtty_demo.c $@
	$(MAKE) TARGET=bell MAIN=bell.c $@
.PHONY: all clean
else
SRCS       := $(MAIN) xtty.c vt.c xterm_screen.c heap.c
EXTRA_OBJS := xterm.o
include ../_mk/tmux.mk
CFLAGS     += -DX11_BACKEND

xterm.o: ../_lib/xterm.c ../_lib/xterm.h
	$(CC) $(CFLAGS) -DXTERM_LIB_ONLY -MMD -MP -c $< -o $@
endif
