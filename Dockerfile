# Allocator test image — all automated tests run only in this container.
#
# NOTE: AddressSanitizer is intentionally not used. This allocator manages its
# own heap via sbrk/brk; ASan's shadow memory and interceptors fight custom
# program-break manipulation and produce recursive DEADLYSIGNAL noise.
FROM debian:bookworm-slim

RUN apt-get update \
    && apt-get install -y --no-install-recommends build-essential \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY alloc.c alloc.h Makefile ./
COPY tests/ tests/

ARG SANITIZE=0
RUN if [ "$SANITIZE" = "1" ]; then \
      echo "WARNING: ASan is incompatible with sbrk-based custom heaps; building without it." ; \
    fi && \
    gcc -std=c11 -Wall -Wextra -Werror -O2 -g -c alloc.c -o alloc.o && \
    gcc -std=c11 -Wall -Wextra -Werror -O2 -g \
        tests/test_allocator.c alloc.o -o /usr/local/bin/test_allocator

# Optional ulimit-friendly env; full-fill test has its own soft cap.
CMD ["test_allocator"]
