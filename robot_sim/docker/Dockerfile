# robot_sim — build + runtime image (Ubuntu 22.04).
# Build context: robot_sim/  (root compose: context ./robot_sim, dockerfile docker/Dockerfile)

# --- dev: toolchain + all build/test deps (also used by e2e/run.sh for ctest) ---
FROM ubuntu:22.04 AS dev
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential cmake ninja-build git ca-certificates \
        libpaho-mqtt-dev libpaho-mqttpp-dev libssl-dev \
        nlohmann-json3-dev libspdlog-dev libcli11-dev libgtest-dev \
        libx264-dev pkg-config \
    && rm -rf /var/lib/apt/lists/*

# --- build: compile + unit tests ---
FROM dev AS build
WORKDIR /src
COPY . .
RUN cmake --preset=release \
    && cmake --build --preset=release \
    && ctest --preset=release

# --- runtime --- (ca-certificates = system trust store for ssl:// without --ca;
# it includes Amazon Root CA 1, which AWS IoT Core ATS endpoints chain to)
FROM ubuntu:22.04
ENV DEBIAN_FRONTEND=noninteractive
# avahi + libnss-mdns: browsers hide their local IP behind an mDNS name
# (Chrome: *.local). The robot has to resolve those names to be reachable,
# so the runtime image ships an mDNS resolver (see docs/run-sheet.md).
RUN apt-get update && apt-get install -y --no-install-recommends \
        libpaho-mqttpp3-1 libpaho-mqtt1.3 libspdlog1 ca-certificates libx264-163 \
        avahi-daemon avahi-utils dbus libnss-mdns \
    && rm -rf /var/lib/apt/lists/*
COPY --from=build /src/build/release/apps/robot_sim/robot_sim /usr/local/bin/robot_sim
# Simulated arena + referee (docker run --entrypoint arena_sim ...).
COPY --from=build /src/build/release/apps/arena_sim/arena_sim /usr/local/bin/arena_sim
ENTRYPOINT ["robot_sim"]
