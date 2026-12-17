.PHONY: all run clean

SERVER ?= irc.libera.chat
PORT   ?= 6667
NICK   ?= frie
CHAN   ?= "\#\#dob"
KEY    ?=
PASS   ?=

PDC_PREFIX ?= C:/projects/pdcurses

all: bic.exe

bic.exe: bic.c
	gcc -Wall -Wextra -D_WIN32_WINNT=0x0600 -I"$(PDC_PREFIX)/include" bic.c -o bic.exe -static -L"$(PDC_PREFIX)/lib" -lpdcurses -lws2_32 -s -Os

run: bic.exe
	bic.exe -s $(SERVER) -p $(PORT) -n $(NICK) -c $(CHAN) $(if $(KEY),-k "$(KEY)",) $(if $(PASS),-P "$(PASS)",)

clean:
	rm -f bic.exe
