# Host unit tests:  make -C lib/test
CC ?= cc
CFLAGS ?= -std=c99 -O1 -Wall -Wextra -Werror -D_DEFAULT_SOURCE -fsanitize=address,undefined
TESTS = test_byte8 test_sha256 test_ft test_ft_attack

all: $(TESTS)
	@for t in $(TESTS); do ./$$t || exit 1; done

test_byte8: test_byte8.c ../byte8.c ../byte8.h
	$(CC) $(CFLAGS) -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0 -Dread=test_read -Dwrite=test_write -o $@ test_byte8.c ../byte8.c

test_sha256: test_sha256.c ../sha256.c ../sha256.h
	$(CC) $(CFLAGS) -o $@ test_sha256.c ../sha256.c

test_ft: test_ft.c test.h ../ft.c ../ft.h ../sha256.c ../sha256.h
	$(CC) $(CFLAGS) -o $@ test_ft.c ../ft.c ../sha256.c

test_ft_attack: test_ft_attack.c test.h ../ft.c ../ft.h ../sha256.c ../sha256.h
	$(CC) $(CFLAGS) -o $@ test_ft_attack.c ../ft.c ../sha256.c

clean:
	rm -rf $(TESTS) *.dSYM

.PHONY: all clean
