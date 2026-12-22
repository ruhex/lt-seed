# syntax=docker/dockerfile:1

FROM debian:bookworm-slim AS builder

ARG BUILD_TYPE=Release
ARG ENABLE_LTO=ON
ARG MARCH_NATIVE=OFF
ARG GC_SECTIONS=ON

RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential \
    ca-certificates \
    cmake \
    git \
    libboost-dev \
    libssl-dev \
    ninja-build \
    nlohmann-json3-dev \
    pkg-config \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY CMakeLists.txt CMakePresets.json ./
COPY cmake ./cmake
COPY patches ./patches
COPY ui ./ui
COPY src ./src
COPY tests ./tests

RUN --mount=type=cache,id=ltseed-build,target=/build \
    g++ -std=c++20 -O2 -Wall -Wextra -Wpedantic -I/src/src \
      /src/tests/test_domain.cpp /src/src/auth.cpp /src/src/settings_store.cpp /src/src/smart_queue.cpp \
      -lcrypto -lssl -o /tmp/test_domain && /tmp/test_domain && rm -f /tmp/test_domain \
    && cmake -S /src -B /build -G Ninja \
    -DCMAKE_BUILD_TYPE=${BUILD_TYPE} \
    -DLT_SEED_ENABLE_LTO=${ENABLE_LTO} \
    -DLT_SEED_MARCH_NATIVE=${MARCH_NATIVE} \
    -DLT_SEED_GC_SECTIONS=${GC_SECTIONS} \
    && cmake --build /build --parallel "$(nproc)" \
    && mkdir -p /out \
    && cp /build/lt-seed /out/lt-seed \
    && strip /out/lt-seed

FROM debian:bookworm-slim AS runtime

RUN apt-get update && apt-get install -y --no-install-recommends \
    ca-certificates \
    libssl3 \
    && rm -rf /var/lib/apt/lists/* \
    && useradd --system --uid 1000 --create-home --shell /usr/sbin/nologin ltseed \
    && mkdir -p /data/downloads /data/state \
    && chown -R ltseed:ltseed /data

COPY --from=builder /out/lt-seed /usr/local/bin/lt-seed

USER ltseed
WORKDIR /data

EXPOSE 8080/tcp 51413/tcp 51413/udp

ENTRYPOINT ["/usr/local/bin/lt-seed"]
CMD ["--listen", "0.0.0.0", "--port", "8080", "--bt-port", "51413", \
     "--save-path", "/data/downloads", "--state-dir", "/data/state", \
     "--client-profile", "qbittorrent-5.0.4", "--resume-interval", "600"]
