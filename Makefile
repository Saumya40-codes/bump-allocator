CC       ?= gcc
CFLAGS   ?= -std=c11 -Wall -Wextra -Werror -O2 -g
SRC      := alloc.c
OBJ      := alloc.o
TEST_SRC := tests/test_allocator.c
TEST_BIN := test_allocator
IMAGE    := allocator-tests

.PHONY: all clean lib test test-docker test-docker-oom demo

all: lib

lib: $(OBJ)

$(OBJ): $(SRC) alloc.h
	$(CC) $(CFLAGS) -c $(SRC) -o $(OBJ)

# Local link of tests (for iteration). Prefer `make test-docker` as CI gate.
$(TEST_BIN): $(OBJ) $(TEST_SRC) alloc.h
	$(CC) $(CFLAGS) $(TEST_SRC) $(OBJ) -o $(TEST_BIN)

test: $(TEST_BIN)
	@echo "NOTE: Prefer 'make test-docker' — host runs are for dev only."
	./$(TEST_BIN)

# Primary test entrypoint: build & run exclusively inside Docker.
test-docker:
	docker build -t $(IMAGE) .
	docker run --rm $(IMAGE)

# Same image with a tight address-space limit to force sbrk failure paths.
test-docker-oom:
	docker build -t $(IMAGE) .
	docker run --rm --memory=64m --memory-swap=64m $(IMAGE)

demo: $(OBJ) demo.c
	$(CC) $(CFLAGS) demo.c $(OBJ) -o demo
	./demo

clean:
	rm -f $(OBJ) $(TEST_BIN) demo
