# Multi-stage build of libkeeper-web.
#   docker build -f web/Dockerfile -t libkeeper-web .     (context = repo root: needs docs/genres.json;
#   web/Dockerfile.dockerignore keeps everything else out of the context)
#   docker run --rm -p 8080:8080 \
#     -v /path/to/books.sqlite:/data/libkeeper.sqlite:ro -v /path/to/library/folder:/library:ro \
#     -e LIBKEEPER_PASSWORD=change-me -e LIBKEEPER_IMMUTABLE=1 libkeeper-web
# /library = the collection's own library folder. Several collections in one container:
# web/deploy/compose.example.yaml + libkeeper-web.collections.example.toml.
# See docs/web.md for the read-only/WAL notes.

FROM rust:1.93-bookworm AS build
WORKDIR /src/web
COPY docs/genres.json /src/docs/genres.json
COPY web/Cargo.toml web/Cargo.lock ./
COPY web/src ./src
COPY web/static ./static
RUN cargo build --release --locked && strip target/release/libkeeper-web

FROM debian:bookworm-slim
RUN useradd --system --uid 10001 --no-create-home --shell /usr/sbin/nologin libkeeper
COPY --from=build /src/web/target/release/libkeeper-web /usr/local/bin/libkeeper-web
USER libkeeper
ENV LIBKEEPER_DB=/data/libkeeper.sqlite \
    LIBKEEPER_LIBRARY_ROOT=/library \
    LIBKEEPER_BIND=0.0.0.0:8080 \
    RUST_LOG=info
VOLUME ["/data", "/library"]
EXPOSE 8080
HEALTHCHECK --interval=60s --timeout=5s CMD ["/bin/bash", "-c", "exec 3<>/dev/tcp/127.0.0.1/8080 && printf 'GET /health HTTP/1.0\\r\\n\\r\\n' >&3 && grep -q '\"ok\"' <&3"]
ENTRYPOINT ["/usr/local/bin/libkeeper-web"]
