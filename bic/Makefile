.PHONY: all run clean

SERVER ?= irc.libera.chat
PORT   ?= 6667
NICK   ?= fria
CHAN   ?= "\#pantasya"
KEY    ?=
PASS   ?= FEA-040100nena

PDC_PREFIX ?= C:/projects/pdcurses

all: bic.exe

bic.exe: bic.c
	gcc -g -Wall -Wextra -DPDC_WIDE -D_WIN32_WINNT=0x0600 -I"$(PDC_PREFIX)/include" bic.c -o bic.exe -static -L"$(PDC_PREFIX)/lib" -lpdcurses -lws2_32

run: bic.exe
	bic.exe -s $(SERVER) -p $(PORT) -n $(NICK) -c $(CHAN) $(if $(KEY),-k "$(KEY)",) $(if $(PASS),-P "$(PASS)",)

clean:
	rm -f bic.exe
