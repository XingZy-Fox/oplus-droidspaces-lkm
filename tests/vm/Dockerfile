FROM debian:bookworm-slim

# amd64 host, aarch64 guest: the test programs are cross-compiled for the
# guest and the guest gets an aarch64 busybox.
RUN dpkg --add-architecture arm64 \
 && apt-get update \
 && apt-get install -y --no-install-recommends \
      qemu-system-arm cpio ca-certificates busybox-static \
      gcc-aarch64-linux-gnu libc6-dev-arm64-cross \
 && apt-get download busybox-static:arm64 \
 && dpkg -x busybox-static_*_arm64.deb /tmp/bb \
 && cp /tmp/bb/bin/busybox /usr/local/bin/busybox-arm64 \
 && rm -rf /tmp/bb busybox-static_*.deb /var/lib/apt/lists/*
