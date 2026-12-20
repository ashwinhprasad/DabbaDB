# docker/Dockerfile
FROM ubuntu:24.04

ENV DEBIAN_FRONTEND=noninteractive
ENV CONAN_HOME=/root/.conan2

RUN apt-get update && apt-get install -y \
    build-essential \
    cmake \
    ninja-build \
    python3 \
    python3-pip \
    python3-venv \
    git \
    curl \
    gdb \
    pkg-config \
    libgrpc++-dev \
    libprotobuf-dev \
    protobuf-compiler-grpc \
    libreadline-dev \
    libcpp-httplib-dev \
    nlohmann-json3-dev \
    && rm -rf /var/lib/apt/lists/*

# Install Conan in an isolated venv to avoid PEP 668 issues
RUN python3 -m venv /opt/conan-venv && \
    /opt/conan-venv/bin/pip install --upgrade pip && \
    /opt/conan-venv/bin/pip install conan

ENV PATH="/opt/conan-venv/bin:$PATH"

# Set up the default Conan profile
RUN conan profile detect --force

WORKDIR /workspace