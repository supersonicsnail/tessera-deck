# /opt/esp of espressif/idf, cut down to what an ESP32-P4 build of esp/ reads: 8.6 GB becomes a few hundred MB.
#
#   docker build -f tools/ci/idf-slim.Dockerfile --output type=local,dest=/opt/esp tools/ci
#
# CI unpacks the result at /opt/esp of an ubuntu-24.04 runner (the image is Ubuntu 24.04 too, so its Python and
# libraries fit) and keeps it in the Actions cache; tools/ci/idf-env.sh puts it on the PATH. The `image` target is
# the same files in a small image, for a machine that is not Ubuntu 24.04.
#
# Left out: the other chips, picolibc (esp/sdkconfig uses newlib), gdb, QEMU, OpenOCD, clangd and the git history.
# A build that needs one of them stops with a missing file; take its line out below.
FROM espressif/idf:v6.1.1 AS full
SHELL ["/bin/bash", "-euo", "pipefail", "-c"]
RUN mkdir -p /slim/bin /slim/tools; \
    git -C /opt/esp/idf describe --match='v*.*' > /slim/idf-version; \
    cp -a /opt/esp/tools/{cmake,esp-rom-elfs,riscv32-esp-elf} /slim/tools/; \
    cp -a /opt/esp/{python_env,idf-env.json,espidf.constraints.*.txt} /slim/; \
    tar -C /opt/esp --exclude='.git*' --exclude=idf/docs --exclude=idf/examples -c idf | tar -C /slim -x; \
    mv /slim/idf-version /slim/idf/version.txt  # what the build asks git for when this file is missing
# The toolchain: one hard-float library set (the P4's) and one without (its low-power core's)
RUN cd /slim/tools/riscv32-esp-elf/*/riscv32-esp-elf; \
    rm -rf picolibc bin/*-lto-dump share; \
    find . -type d -name 'rv32*' ! -name rv32imafc_zicsr_zifencei_zaamo_zalrsc ! -name rv32imac_zicsr_zifencei_zaamo_zalrsc -prune -exec rm -rf {} +; \
    rm -f riscv32-esp-elf/lib/*.a riscv32-esp-elf/lib/no-rtti/*.a; \
    cd /slim/tools/cmake/*; rm -rf doc man bin/{ccmake,cmake-gui,cpack}
# ESP-IDF: tests and the other chips' files. The component folders themselves stay: each adds its Kconfig to sdkconfig.h
RUN cd /slim/idf/components; \
    find . -type d \( -name test_apps -o -name host_test -o -name 'lib_esp32*' \) -prune -exec rm -rf {} +; \
    find . -type d -name 'esp32*' ! -name 'esp32p4*' -prune -exec rm -rf {} +; \
    rm -rf openthread/openthread/{tests,third_party}; \
    rm -rf ../tools/{test_apps,test_*/}
# ccache as one static file: neither the runner nor ESP-IDF's own version of it has to match
ADD --checksum=sha256:fd8e69ccb112308b60e4d2af96dab4f862f92118d115a10510bd6bfd8f52285b \
    https://github.com/ccache/ccache/releases/download/v4.14.4/ccache-4.14.4-linux-x86_64-musl-static.tar.xz /tmp/ccache.tar.xz
RUN tar -C /slim/bin --strip-components=1 --no-same-owner -xf /tmp/ccache.tar.xz --wildcards '*/ccache'; /slim/bin/ccache --version | head -1

FROM ubuntu:24.04 AS image
RUN apt-get update -qq && apt-get install -y -qq --no-install-recommends ca-certificates g++ git ninja-build python3 && rm -rf /var/lib/apt/lists/*
COPY --from=full /slim /opt/esp

FROM scratch AS tree
COPY --from=full /slim /
