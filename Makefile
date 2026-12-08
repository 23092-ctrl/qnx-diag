# Build for QNX 8.0 x86_64. Source the SDP environment first (in bash):
#   source ~/qnx800/qnxsdp-env.sh && make
CC = qcc -Vgcc_ntox86_64
CFLAGS = -std=c11 -D_QNX_SOURCE -Wall -Wextra -O2
OUT = build

all: $(OUT)/qnx-diag $(OUT)/brake_monitor $(OUT)/faultinject

$(OUT)/qnx-diag: src/main.c src/uds.c src/qnx_sys.c src/diag.h | $(OUT)
	$(CC) $(CFLAGS) -o $@ src/main.c src/uds.c src/qnx_sys.c -lsocket

$(OUT)/brake_monitor: src/brake_monitor.c | $(OUT)
	$(CC) $(CFLAGS) -o $@ $<

$(OUT)/faultinject: src/faultinject.c | $(OUT)
	$(CC) $(CFLAGS) -o $@ $<

$(OUT):
	mkdir -p $@

clean:
	rm -rf $(OUT)
