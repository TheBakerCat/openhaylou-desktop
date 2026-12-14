FROM debian:bookworm-slim AS builder

ARG SDL3_VERSION=3.2.10

RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential \
    ca-certificates \
    cmake \
    curl \
    g++ \
    gcc \
    libcairo2-dev \
    libdbus-1-dev \
    libfreetype-dev \
    libharfbuzz-dev \
    libx11-dev \
    libxcursor-dev \
    libxext-dev \
    libxfixes-dev \
    libxi-dev \
    libxkbcommon-dev \
    libxrandr-dev \
    libxss-dev \
    ninja-build \
    pkg-config \
    && rm -rf /var/lib/apt/lists/*

RUN curl -fsSL "https://github.com/libsdl-org/SDL/releases/download/release-${SDL3_VERSION}/SDL3-${SDL3_VERSION}.tar.gz" -o /tmp/sdl3.tar.gz \
    && mkdir -p /tmp/sdl3-src \
    && tar -xzf /tmp/sdl3.tar.gz -C /tmp/sdl3-src --strip-components=1 \
    && cmake -S /tmp/sdl3-src -B /tmp/sdl3-build -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX=/usr/local \
        -DSDL_TESTS=OFF \
        -DSDL_EXAMPLES=OFF \
    && cmake --build /tmp/sdl3-build --parallel \
    && cmake --install /tmp/sdl3-build \
    && rm -rf /tmp/sdl3.tar.gz /tmp/sdl3-src /tmp/sdl3-build

WORKDIR /src
COPY . .

RUN cmake -S . -B /build-tests -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DOPENHAYLOU_DESKTOP_BUILD_TESTS=ON \
    && cmake --build /build-tests --parallel \
    && ctest --test-dir /build-tests --output-on-failure \
    && rm -rf /build-tests \
    && cmake -S . -B /build -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DOPENHAYLOU_DESKTOP_BUILD_TESTS=OFF \
        -DOPENHAYLOU_ENABLE_DEMO_MODELS=OFF \
    && cmake --build /build --parallel \
    && mkdir -p /out/usr/local/bin \
    && cp /build/openhaylou_desktop /out/usr/local/bin/openhaylou_desktop

FROM debian:bookworm-slim

RUN apt-get update && apt-get install -y --no-install-recommends \
    libcairo2 \
    libdbus-1-3 \
    libfreetype6 \
    libharfbuzz0b \
    libstdc++6 \
    libx11-6 \
    && rm -rf /var/lib/apt/lists/*

COPY --from=builder /usr/local /usr/local
COPY --from=builder /out/usr/local/bin/openhaylou_desktop /usr/local/bin/openhaylou_desktop
RUN ldconfig

ENTRYPOINT ["openhaylou_desktop"]
