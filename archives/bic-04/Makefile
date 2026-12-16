.PHONY: all run clean

SERVER ?= irc.libera.chat
PORT   ?= 6667
NICK   ?= frie
CHAN   ?= "\#pantasya"

all: bic.exe

bic.exe: bic.c
	gcc -g -Wall -Wextra -D_WIN32_WINNT=0x0600 bic.c -o bic.exe -static -lpdcurses -lws2_32

run: bic.exe
	bic.exe -s $(SERVER) -p $(PORT) -n $(NICK) -c $(CHAN)

clean:
	rm -f bic.exe
