# Multi-stage build of libkeeper-web, with the desktop `libkeeper` binary for its converter and
# mailer ("Convert to EPUB/KEPUB/AZW3/MOBI", Send to Kindle; LIBKEEPER_CONVERTER below).
#   docker build -f web/Dockerfile -t libkeeper-web .     (context = repo root: needs docs/genres.json
#   and the desktop sources; web/Dockerfile.dockerignore keeps everything else out of the context)
#   docker run --rm -p 8080:8080 \
#     -v /path/to/books.sqlite:/data/libkeeper.sqlite:ro -v /path/to/library/folder:/library:ro \
#     -e LIBKEEPER_PASSWORD=change-me -e LIBKEEPER_IMMUTABLE=1 libkeeper-web
# /library = the collection's own library folder. Several collections in one container:
# web/deploy/compose.example.yaml + libkeeper-web.collections.example.toml.
# See docs/web.md for the read-only/WAL notes.

FROM rust:1.93-trixie AS build
WORKDIR /src/web
COPY docs/genres.json /src/docs/genres.json
COPY web/Cargo.toml web/Cargo.lock ./
COPY web/src ./src
COPY web/static ./static
RUN cargo build --release --locked && strip target/release/libkeeper-web

# The desktop app, used here only on the command line (--convert, --send-mail).
FROM debian:trixie AS desktop
RUN apt-get update && apt-get install -y --no-install-recommends \
        cmake ninja-build g++ qt6-base-dev zlib1g-dev libsqlite3-dev \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY CMakeLists.txt ./
COPY src ./src
COPY packaging/icons ./packaging/icons
COPY resources/hyphenation ./resources/hyphenation
RUN cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF \
    && cmake --build build --target libkeeper \
    && strip build/libkeeper

FROM debian:trixie-slim
# Qt run-time libraries of the desktop binary; ca-certificates + libssl for SMTP over TLS.
# Mesa (OpenGL drivers, LLVM: ~200 MB) comes with Qt GUI but is never loaded on the command line,
# so it is removed again.
RUN apt-get update && apt-get install -y --no-install-recommends \
        libqt6widgets6 libqt6network6 libqt6sql6 libqt6sql6-sqlite libqt6concurrent6 \
        zlib1g libsqlite3-0 libssl3t64 ca-certificates \
    && dpkg --remove --force-depends libgl1-mesa-dri libglx-mesa0 libegl-mesa0 mesa-libgallium \
        libllvm19 libz3-4 libvulkan1 \
    && rm -rf /var/lib/apt/lists/* /usr/share/doc /usr/share/man \
    && useradd --system --uid 10001 --no-create-home --shell /usr/sbin/nologin libkeeper
COPY --from=build /src/web/target/release/libkeeper-web /usr/local/bin/libkeeper-web
COPY --from=desktop /src/build/libkeeper /usr/local/bin/libkeeper
USER libkeeper
ENV LIBKEEPER_DB=/data/libkeeper.sqlite \
    LIBKEEPER_LIBRARY_ROOT=/library \
    LIBKEEPER_BIND=0.0.0.0:8080 \
    LIBKEEPER_CONVERTER=/usr/local/bin/libkeeper \
    QT_QPA_PLATFORM=offscreen \
    LANG=C.UTF-8 \
    HOME=/tmp \
    RUST_LOG=info
VOLUME ["/data", "/library"]
EXPOSE 8080
HEALTHCHECK --interval=60s --timeout=5s CMD ["/bin/bash", "-c", "exec 3<>/dev/tcp/127.0.0.1/8080 && printf 'GET /health HTTP/1.0\\r\\n\\r\\n' >&3 && grep -q '\"ok\"' <&3"]
ENTRYPOINT ["/usr/local/bin/libkeeper-web"]
