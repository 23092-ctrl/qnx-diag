# Build the codelab programs for QNX 8.0 x86_64. In bash: source ~/qnx800/qnxsdp-env.sh && make
CC = qcc -Vgcc_ntox86_64
CFLAGS = -std=gnu11 -Wall -Wextra -O2
PROGS = 01_death 02_watch crash victim

all: $(PROGS)

%: %.c
	$(CC) $(CFLAGS) -o $@ $<

clean:
	rm -f $(PROGS)

.PHONY: all clean
