# Builds the self-contained Linux x86-64 archive: mcc51 linked statically
# against LLVM and Clang, with SDCC's assembler and linker beside it.
# Ubuntu 22.04 sets the oldest glibc the archive runs on (2.35).
FROM ubuntu:22.04

ARG LLVM_MAJOR=23
ARG SDCC_VERSION=4.6.0
ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y --no-install-recommends \
        bison bzip2 ca-certificates curl file flex g++ git gnupg libboost-dev \
        libzstd-dev make python3 python3-pip texinfo xz-utils zlib1g-dev \
    && rm -rf /var/lib/apt/lists/*
RUN curl -fsSL https://apt.llvm.org/llvm-snapshot.gpg.key | gpg --dearmor -o /usr/share/keyrings/llvm.gpg \
    && echo "deb [signed-by=/usr/share/keyrings/llvm.gpg] http://apt.llvm.org/jammy/ llvm-toolchain-jammy-${LLVM_MAJOR} main" \
        > /etc/apt/sources.list.d/llvm.list \
    && apt-get update && apt-get install -y --no-install-recommends \
        clang-${LLVM_MAJOR} libclang-${LLVM_MAJOR}-dev libclang-common-${LLVM_MAJOR}-dev \
        libpolly-${LLVM_MAJOR}-dev llvm-${LLVM_MAJOR}-dev llvm-${LLVM_MAJOR}-tools \
    && rm -rf /var/lib/apt/lists/*
# Ubuntu 22.04's CMake is older than mcc51 needs.
RUN pip3 install --no-cache-dir 'cmake>=3.24' ninja lit

# Only SDCC's 8051 assembler and linker are shipped. GPL: the release
# carries the same source tarball.
RUN curl -fsSL -o /tmp/sdcc.tar.bz2 \
        "https://downloads.sourceforge.net/project/sdcc/sdcc/${SDCC_VERSION}/sdcc-src-${SDCC_VERSION}.tar.bz2" \
    && mkdir /tmp/sdcc && tar -xjf /tmp/sdcc.tar.bz2 -C /tmp/sdcc --strip-components=1 \
    && cd /tmp/sdcc \
    && ./configure --disable-ucsim --disable-device-lib --disable-packihx --disable-sdcpp \
        --disable-sdcdb --disable-sdbinutils --disable-non-free \
        --disable-z80-port --disable-z180-port --disable-r2k-port --disable-r2ka-port \
        --disable-r3ka-port --disable-r4k-port --disable-r5k-port --disable-r6k-port \
        --disable-sm83-port --disable-tlcs90-port --disable-ez80-port --disable-z80n-port \
        --disable-r800-port --disable-ds390-port --disable-ds400-port --disable-pic14-port \
        --disable-pic16-port --disable-hc08-port --disable-s08-port --disable-stm8-port \
        --disable-pdk13-port --disable-pdk14-port --disable-pdk15-port --disable-pdk16-port \
        --disable-mos6502-port --disable-mos65c02-port --disable-f8-port --disable-f8l-port \
    && make -C sdas/as8051 && make -C sdas/linksrc sdcc-ld8051 \
    && mkdir -p /opt/sdcc/bin && cp bin/sdas8051 bin/sdld /opt/sdcc/bin/ \
    && strip /opt/sdcc/bin/* && cp /tmp/sdcc.tar.bz2 /opt/sdcc/sdcc-src-${SDCC_VERSION}.tar.bz2 \
    && cp COPYING /opt/sdcc/COPYING && rm -rf /tmp/sdcc /tmp/sdcc.tar.bz2

ENV PATH=/usr/lib/llvm-${LLVM_MAJOR}/bin:$PATH
WORKDIR /src
