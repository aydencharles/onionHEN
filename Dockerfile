FROM ubuntu:24.04

ARG HOST_UID=1000
ARG HOST_GID=1000
ARG LLVM_VERSION=18
ARG PS5_SDK_VERSION=v0.45
ARG PACBREW_VERSION=v0.41.1
ARG KEYSTONE_VERSION=0.9.2

ENV DEBIAN_FRONTEND=noninteractive \
    PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk \
    KEYSTONE_PREFIX=/usr/local \
    LLVM_CONFIG="/usr/lib/llvm-${LLVM_VERSION}/bin/llvm-config" \
    PATH="/usr/local/bin:/usr/lib/llvm-${LLVM_VERSION}/bin:/opt/ps5-payload-sdk/bin:${PATH}"

RUN apt-get update && apt-get install -y --no-install-recommends \
      bash \
      build-essential \
      ca-certificates \
      "clang-${LLVM_VERSION}" \
      cmake \
      curl \
      git \
      librsvg2-bin \
      "lld-${LLVM_VERSION}" \
      "llvm-${LLVM_VERSION}" \
      make \
      nasm \
      yasm \
      nodejs \
      npm \
      meson \
      ninja-build \
      passwd \
      pkg-config \
      python3 \
      unzip \
      xz-utils \
    && ln -sf "/usr/lib/llvm-${LLVM_VERSION}/bin/llvm-config" /usr/local/bin/llvm-config \
    && git config --system --add safe.directory /workspace \
    && git config --system --add safe.directory /tmp/onionhen-build \
    && rm -rf /var/lib/apt/lists/*

COPY scripts/install-libkqueue.sh /tmp/install-libkqueue.sh
RUN sed -i 's/\r$//' /tmp/install-libkqueue.sh && sh /tmp/install-libkqueue.sh && rm /tmp/install-libkqueue.sh

# Prebuilt PS5 payload SDK + pacbrew libraries (aligned with .github/workflows/nightly.yml).
RUN set -eu; \
    tmp="$(mktemp -d)"; \
    curl -fsSL --retry 3 -o "${tmp}/sdk.zip" \
      "https://github.com/ps5-payload-dev/sdk/releases/download/${PS5_SDK_VERSION}/ps5-payload-sdk.zip"; \
    unzip -q "${tmp}/sdk.zip" -d "${tmp}/sdk"; \
    mv "${tmp}/sdk/ps5-payload-sdk" "${PS5_PAYLOAD_SDK}"; \
    hb="opt/ps5-payload-sdk/target/user/homebrew"; \
    curl -fsSL --retry 3 \
      "https://github.com/ps5-payload-dev/pacbrew-repo/releases/download/${PACBREW_VERSION}/ps5-payload-dev.tar.gz" | \
      tar -xz -C "${PS5_PAYLOAD_SDK}" --strip-components=2 "${hb}/include" "${hb}/lib" "${hb}/etc"; \
    test -f "${PS5_PAYLOAD_SDK}/target/lib/libc++.a"; \
    test -f "${PS5_PAYLOAD_SDK}/target/user/homebrew/lib/libcurl.a"; \
    test -f "${PS5_PAYLOAD_SDK}/target/user/homebrew/etc/ca-bundle.crt"; \
    rm -rf "${tmp}"

# Host Keystone static library for source/util/tests (aligned with .github/workflows/nightly.yml).
RUN set -eu; \
    tmp="$(mktemp -d)"; \
    curl -fsSL --retry 3 \
      "https://github.com/keystone-engine/keystone/archive/refs/tags/${KEYSTONE_VERSION}.tar.gz" | \
      tar -xz -C "${tmp}"; \
    ksrc="${tmp}/keystone-${KEYSTONE_VERSION}"; \
    sed -i '/^#include <cstddef>/a #include <cstdint>' \
      "${ksrc}/llvm/include/llvm/ADT/STLExtras.h"; \
    sed -i 's/CMP0051 OLD/CMP0051 NEW/g' \
      "${ksrc}/CMakeLists.txt" \
      "${ksrc}/llvm/CMakeLists.txt"; \
    cmake -S "${ksrc}" -B "${tmp}/build" -G Ninja \
      -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
      -DBUILD_SHARED_LIBS=OFF \
      -DLLVM_TARGETS_TO_BUILD=X86 \
      -DBUILD_LIBS_ONLY=ON \
      -DCMAKE_INSTALL_PREFIX="${KEYSTONE_PREFIX}" \
      -DCMAKE_INSTALL_LIBDIR=lib; \
    cmake --build "${tmp}/build"; \
    cmake --install "${tmp}/build"; \
    rm -rf "${tmp}"

WORKDIR /workspace
COPY . /workspace

RUN find /workspace -type f \( -name "*.sh" -o -name "*.bash" \) -print0 | xargs -0 -r sed -i 's/\r$//' && \
    if getent group "${HOST_GID}" >/dev/null; then \
      builder_group="$(getent group "${HOST_GID}" | cut -d: -f1)"; \
    else \
      groupadd --gid "${HOST_GID}" builder; \
      builder_group=builder; \
    fi && \
    existing_user="$(getent passwd "${HOST_UID}" | cut -d: -f1 || true)" && \
    if [ -n "${existing_user}" ] && [ "${existing_user}" != builder ]; then \
      usermod --login builder "${existing_user}" && \
      usermod --home /home/builder --move-home builder; \
    elif ! id builder >/dev/null 2>&1; then \
      useradd --uid "${HOST_UID}" --gid "${HOST_GID}" --create-home --shell /bin/bash builder; \
    fi && \
    usermod --gid "${HOST_GID}" --shell /bin/bash builder && \
    chown -R builder:"${builder_group}" /workspace

USER builder
CMD ["/bin/bash", "-lc", "set -euo pipefail; rm -rf /tmp/onionhen-build; cp -a /workspace/. /tmp/onionhen-build; python3 -c \"from pathlib import Path; files=list(Path('/tmp/onionhen-build').rglob('*.sh'))+list(Path('/tmp/onionhen-build').rglob('*.bash')); [p.write_bytes(p.read_bytes().replace(bytes([13]), bytes())) for p in files]\"; cd /tmp/onionhen-build; ./scripts/build.sh --jobs 8; rm -rf /workspace/build; cp -a /tmp/onionhen-build/build /workspace/build"]
