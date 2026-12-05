# syntax=docker/dockerfile:1

# Pin to an immutable @sha256 digest for production builds (e.g. rust:1.96.0-alpine@sha256:...).
ARG RUST_IMAGE=rust:1.96.0-alpine
FROM ${RUST_IMAGE} AS builder
WORKDIR /build

COPY crates/ass-sync/Cargo.toml crates/ass-sync/Cargo.lock ./
COPY crates/ass-sync/src ./src

RUN set -eux; \
    target="$(rustc -vV | sed -n 's/^host: //p')"; \
    RUSTFLAGS="-C target-feature=+crt-static" cargo build --release --locked --target "$target" --bin ass_sync_server; \
    cp "target/$target/release/ass_sync_server" /tmp/ass_sync_server; \
    strip /tmp/ass_sync_server; \
    mkdir -p /rootfs/etc /rootfs/data; \
    printf 'ass:x:10001:10001:ass:/nonexistent:/sbin/nologin\n' > /rootfs/etc/passwd; \
    printf 'ass:x:10001:\n' > /rootfs/etc/group; \
    chown 10001:10001 /rootfs/data; \
    chmod 0700 /rootfs/data

FROM scratch
COPY --from=builder /rootfs/etc/passwd /etc/passwd
COPY --from=builder /rootfs/etc/group /etc/group
COPY --from=builder /tmp/ass_sync_server /usr/local/bin/ass_sync_server
COPY --from=builder --chown=10001:10001 /rootfs/data /data

EXPOSE 8787
VOLUME ["/data"]
USER 10001:10001

HEALTHCHECK --interval=30s --timeout=3s --start-period=5s --retries=3 \
  CMD ["/usr/local/bin/ass_sync_server", "--healthcheck", "--bind", "127.0.0.1:8787"]

ENTRYPOINT ["/usr/local/bin/ass_sync_server"]
CMD ["--bind", "0.0.0.0:8787", "--data", "/data"]
