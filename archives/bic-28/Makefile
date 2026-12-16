.PHONY: all run clean

SERVER ?= irc.undernet.org
PORT   ?= 6667
NICK   ?= frie
CHAN   ?= "\#pantasya"
KEY    ?=
PASS   ?=

PDC_PREFIX ?= C:/projects/pdcurses

all: bic.exe

bic.exe: bic.c
	gcc -g -Wall -Wextra -DPDC_WIDE -D_WIN32_WINNT=0x0600 -I"$(PDC_PREFIX)/include" bic.c -o bic.exe -static -L"$(PDC_PREFIX)/lib" -lpdcurses -lws2_32

run0: bic.exe
	bic.exe -s $(SERVER) -p $(PORT) -n fria -c $(CHAN) $(if $(KEY),-k "$(KEY)",) $(if $(PASS),-P "$(PASS)",)

run1: bic.exe
	bic.exe -s $(SERVER) -p $(PORT) -n frie -c $(CHAN) $(if $(KEY),-k "$(KEY)",) $(if $(PASS),-P "$(PASS)",)

clean:
	rm -f bic.exe
