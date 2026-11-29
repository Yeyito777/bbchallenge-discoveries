CC ?= gcc
CFLAGS ?= -O2 -g -Wall -Wextra -std=gnu11 -pthread
all: libcert.a
libcert.a: cert.o
	ar rcs $@ $^
cert.o: cert.c cert.h
	$(CC) $(CFLAGS) -c cert.c
cert_test: cert_test.c libcert.a
	$(CC) $(CFLAGS) -o $@ cert_test.c libcert.a
test: cert_test
	./cert_test
clean:
	rm -f cert.o libcert.a cert_test
.PHONY: all test clean
