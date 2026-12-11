# nn on the Mac / Linux: nn-host (host.c) and the tests. README.md.
#   make            build/nn-host
#   make test       the C network against the trainer's integer one (train/check.py) and the answers
#   make model      train/nn.bin: a new model (train/train.py; needs train/.venv: README)
CC     ?= cc
CFLAGS ?= -O2 -std=c99 -Wall -Wextra -Werror -pedantic
B = build
PY = train/.venv/bin/python

$(B)/nn-host: nn.c nn.h host.c | $(B)
	$(CC) $(CFLAGS) -DNN_MALLOC=nn_host_malloc -o $@ nn.c host.c

$(B):
	mkdir -p $@

model:
	cd train && ../$(PY) train.py

test: $(B)/nn-host
	$(PY) train/check.py $(B)/nn-host train/nn.bin
	sh test/answers.sh $(B)/nn-host train/nn.bin

clean:
	rm -rf $(B)
.PHONY: model test clean
