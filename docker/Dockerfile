# Build and run PennCloud in one container.
#   docker build -t penncloud-dev docker/
#   docker run --rm -it -v "$PWD":/src -w /src -p 8000:8000 -p 9000-9002:9000-9002 penncloud-dev
FROM ubuntu:24.04

ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential pkg-config \
        protobuf-compiler protobuf-compiler-grpc libprotobuf-dev libgrpc++-dev \
        libssl-dev libboost-filesystem-dev libboost-system-dev libcurl4-openssl-dev \
        lsof netcat-openbsd procps psmisc curl ca-certificates python3 \
    && rm -rf /var/lib/apt/lists/*
