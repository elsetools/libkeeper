# Multi-stage build of fb2lib-web.
#   docker build -f web/Dockerfile -t fb2lib-web .     (context = repo root: needs docs/genres.json;
#   web/Dockerfile.dockerignore keeps everything else out of the context)
#   docker run --rm -p 8080:8080 \
#     -v /path/to/db-folder:/data:ro -v /media/library:/library:ro \
#     -e FB2LIB_DB=/data/fb2lib.sqlite -e FB2LIB_PASSWORD=change-me \
#     -e FB2LIB_IMMUTABLE=1 fb2lib-web
# See docs/web.md for the read-only/WAL notes.

FROM rust:1.93-bookworm AS build
WORKDIR /src/web
COPY docs/genres.json /src/docs/genres.json
COPY web/Cargo.toml web/Cargo.lock ./
COPY web/src ./src
COPY web/static ./static
RUN cargo build --release --locked && strip target/release/fb2lib-web

FROM debian:bookworm-slim
RUN useradd --system --uid 10001 --no-create-home --shell /usr/sbin/nologin fb2lib
COPY --from=build /src/web/target/release/fb2lib-web /usr/local/bin/fb2lib-web
USER fb2lib
ENV FB2LIB_DB=/data/fb2lib.sqlite \
    FB2LIB_LIBRARY_ROOT=/library \
    FB2LIB_BIND=0.0.0.0:8080 \
    RUST_LOG=info
VOLUME ["/data", "/library"]
EXPOSE 8080
HEALTHCHECK --interval=60s --timeout=5s CMD ["/bin/bash", "-c", "exec 3<>/dev/tcp/127.0.0.1/8080 && printf 'GET /health HTTP/1.0\\r\\n\\r\\n' >&3 && grep -q '\"ok\"' <&3"]
ENTRYPOINT ["/usr/local/bin/fb2lib-web"]
