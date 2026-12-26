# The reproducible build of the canister. The base image is pinned by digest and
# the toolchain by version. --platform=linux/amd64 must stay, so that every
# machine makes the same bytes.
FROM --platform=linux/amd64 python:3.11-slim-bookworm@sha256:528257d48c1da0dcecc2e725d1ae34498d60c965f1241e39cd6a85a8859bdf84

# The locale decides the link order, and the hash seed the toolchain's
ENV DEBIAN_FRONTEND=noninteractive LC_ALL=C LANG=C TZ=UTC SOURCE_DATE_EPOCH=0 \
    PYTHONHASHSEED=0 PYTHONDONTWRITEBYTECODE=1

# None of these writes a byte of the wasm, so they are not pinned
RUN apt-get update && apt-get install -y --no-install-recommends \
        ca-certificates curl git build-essential clang make xz-utils \
    && rm -rf /var/lib/apt/lists/*

# icpp-pro pins wasi-sdk, Rust and its tools; test/test_build_config.py checks
# that the version is that of requirements.txt
RUN pip install --no-cache-dir icpp-pro==7.6.0 icpp-binaryen==116.0.1 \
    && icpp install-wasi-sdk && icpp install-rust

# Sources are compiled with absolute paths, so this directory is part of the wasm
WORKDIR /app/mail-sender
COPY icpp.toml ./
COPY src ./src/
COPY vendor ./vendor/
RUN icpp build-wasm --generate-bindings no

CMD ["sh", "-c", "cp build/mail-sender.wasm src/mail-sender.did /out/ && cd /out && sha256sum mail-sender.wasm | tee mail-sender.wasm.sha256 && chmod a+r *"]
