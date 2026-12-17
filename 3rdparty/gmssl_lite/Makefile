CC ?= gcc
AR ?= ar
CFLAGS ?= -O2 -std=gnu99

DEFS = -DDEBUG=0 -DENABLE_SM4_ECB -DENABLE_SM4_OFB -DENABLE_SM4_CFB -Iinclude -w

SRCS = \
	src/sm3.c \
	src/sm3_hmac.c \
	src/sm3_kdf.c \
	src/sm3_pbkdf2.c \
	src/sm4.c \
	src/sm4_cbc.c \
	src/sm4_ecb.c \
	src/sm4_ctr.c \
	src/sm4_cfb.c \
	src/sm4_ofb.c \
	src/sm4_gcm.c \
	src/ghash.c \
	src/gf128.c \
	src/hex.c \
	src/debug.c

OBJS = $(SRCS:.c=.o)

all: libgmssl_lite.a

%.o: %.c
	$(CC) $(CFLAGS) $(DEFS) -c $< -o $@

libgmssl_lite.a: $(OBJS)
	$(AR) rcs $@ $^

clean:
	rm -f $(OBJS) libgmssl_lite.a

.PHONY: all clean
