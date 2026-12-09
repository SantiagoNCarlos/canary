# Build the codelab's programs for QNX 8.0 x86_64. Source the SDP first:
#   source ~/qnx800/qnxsdp-env.sh
CC = qcc -Vgcc_ntox86_64
CFLAGS = -Wall -Wextra -O2 -g

all: worker supervisor busy

%: %.c common.h
	$(CC) $(CFLAGS) -o $@ $<

clean:
	rm -f worker supervisor busy
