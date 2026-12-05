FROM --platform=linux/arm64 debian:bullseye-slim

RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential cmake pkg-config libsdl1.2-dev libsdl-ttf2.0-dev libsdl-image1.2-dev \
    libsdl2-dev libevdev-dev libzip-dev libxml2-dev ca-certificates \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
CMD ["make", "build/reader"]
