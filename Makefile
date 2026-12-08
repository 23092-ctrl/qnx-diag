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

# Fuzzing on the host (Linux, clang): the real DoIP and UDS code with QNX stand-ins (fuzz/stubs.c),
# under AddressSanitizer and UndefinedBehaviorSanitizer. make fuzz; then e.g.
#   build/fuzz_doip -max_total_time=600 fuzz/corpus/doip
FUZZ_CC = clang -g -O1 -std=c11 -D_GNU_SOURCE -Ifuzz/include -Isrc \
	-fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all

fuzz: | $(OUT)
	$(FUZZ_CC) -o $(OUT)/fuzz_doip fuzz/fuzz_doip.c src/uds.c fuzz/stubs.c
	$(FUZZ_CC) -o $(OUT)/fuzz_uds fuzz/fuzz_uds.c src/uds.c fuzz/stubs.c

.PHONY: all clean fuzz
