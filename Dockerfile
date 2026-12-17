# Stage 1: build static binary for target architecture
FROM alpine:3.20 AS builder
ARG TARGETARCH
RUN apk add --no-cache gcc musl-dev
WORKDIR /src
COPY sys_health.c .
RUN gcc -Os -static -s -std=c11 -Wall -Wextra -Wpedantic -o /sys_health sys_health.c

# Stage 2: final FROM scratch image (~114 KB)
FROM scratch
COPY --from=builder /sys_health /sys_health
ENTRYPOINT ["/sys_health"]
