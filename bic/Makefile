.PHONY: all run0 run1 clean

PDC_PREFIX ?= C:/projects/pdcurses
SRCS = bic.c

all: bic.exe

bic.exe: $(SRCS)
	gcc -Wall -Wextra -D_WIN32_WINNT=0x0600 -I"$(PDC_PREFIX)/include" $(SRCS) -o bic.exe -static -L"$(PDC_PREFIX)/lib" -lpdcurses -lws2_32 -s -Os

clean:
	rm -f bic.exe
