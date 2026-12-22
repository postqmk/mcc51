# syntax=docker/dockerfile:1
# mcc51 on Arch Linux, built from this tree with the in-tree PKGBUILD.
#   docker build -t mcc51 .
#   docker run --rm -v "$PWD:/work" mcc51 make -C examples/blink
FROM archlinux:latest AS build
RUN pacman -Syu --noconfirm --needed base-devel clang cmake llvm ninja python sdcc \
    && useradd -m builder
COPY --chown=builder . /src
USER builder
WORKDIR /src/packaging/arch
RUN makepkg --noconfirm

FROM archlinux:latest
# mcc51 uses SDCC's assembler and linker, not its C libraries (/usr/share/sdcc).
RUN --mount=type=bind,from=build,source=/src/packaging/arch,target=/pkg \
    pacman -Syu --noconfirm make \
    && pacman -U --noconfirm /pkg/mcc51-*.pkg.tar.zst \
    && rm -rf /usr/share/sdcc \
    && pacman -Scc --noconfirm
# Check that the image compiles something.
RUN cp -r /usr/share/mcc51/examples/blink /tmp/blink \
    && make -C /tmp/blink \
    && test -s /tmp/blink/blink.hex \
    && rm -rf /tmp/blink
WORKDIR /work
CMD ["mcc51", "--version"]
