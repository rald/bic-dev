.PHONY: all run clean

PDC_PREFIX ?= C:/projects/pdcurses

all: bic.exe

bic.exe: bic.c
	gcc -Wall -Wextra -D_WIN32_WINNT=0x0600 -I"$(PDC_PREFIX)/include" bic.c -o bic.exe -static -L"$(PDC_PREFIX)/lib" -lpdcurses -lws2_32 -s -Os

run0:
	bic -s irc.libera.chat -p 6667 -n fria -c "##dob" -P FEA-040100nena

run1:
	bic -s seattle.wa.us.undernet.org -p 6667 -n fria -c "#makati"

clean:
	rm -f bic.exe
