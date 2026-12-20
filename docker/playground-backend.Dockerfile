# docker/playground-backend.Dockerfile
#
# Builds and runs the playground's C++ HTTP server. Builds from the repo root context.
FROM ubuntu:24.04 AS build

ENV DEBIAN_FRONTEND=noninteractive
ENV CONAN_HOME=/root/.conan2

RUN apt-get update && apt-get install -y \
    build-essential cmake ninja-build python3 python3-pip python3-venv git curl \
    && rm -rf /var/lib/apt/lists/*

RUN python3 -m venv /opt/conan-venv && \
    /opt/conan-venv/bin/pip install --upgrade pip && \
    /opt/conan-venv/bin/pip install conan
ENV PATH="/opt/conan-venv/bin:$PATH"
RUN conan profile detect --force

WORKDIR /src

# Dependencies first, so editing C++ sources does not re-resolve them.
COPY conanfile.py .
RUN conan install . --output-folder=build --build=missing \
    -o "&:playground=True" -o "&:tests=False" -s build_type=Release -s compiler.cppstd=20

COPY CMakeLists.txt .
COPY src src
COPY playground/backend playground/backend

RUN cmake -B build -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE=build/conan_toolchain.cmake \
        -DCMAKE_BUILD_TYPE=Release \
        -DDABBADB_BUILD_TESTS=OFF \
        -DDABBADB_BUILD_SERVER=OFF \
        -DDABBADB_BUILD_PLAYGROUND=ON && \
    cmake --build build --target playground_server

FROM ubuntu:24.04
COPY --from=build /src/build/playground/backend/playground_server /usr/local/bin/playground_server
ENV PLAYGROUND_DATA_DIR=/data
ENV PLAYGROUND_PORT=8080
VOLUME /data
EXPOSE 8080
CMD ["playground_server"]
