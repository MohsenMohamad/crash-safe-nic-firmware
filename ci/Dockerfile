# The project image. Build it with ci/image.sh, which passes both arguments from
# tools/versions.toml.
ARG BASE=missing
FROM ${BASE}
ARG SNAPSHOT
ENV DEBIAN_FRONTEND=noninteractive LANG=C.UTF-8

COPY tools/versions.toml ci/install.py /opt/nict/

# The base image has no CA certificates and no Python. The certificates of the
# building machine are mounted for this step only and do not enter the image.
RUN --mount=type=secret,id=ca,target=/run/ca.crt,mode=0444 \
    set -eu; \
    sed -i 's|http://|https://|' /etc/apt/sources.list.d/ubuntu.sources; \
    printf 'APT::Snapshot "%s";\nAcquire::https::CAInfo "/run/ca.crt";\n' \
        "${SNAPSHOT}" > /etc/apt/apt.conf.d/99nict; \
    apt-get update; \
    apt-get install -y --no-install-recommends python3; \
    SSL_CERT_FILE=/run/ca.crt python3 /opt/nict/install.py /opt/nict/versions.toml; \
    rm -rf /var/lib/apt/lists/* /etc/apt/apt.conf.d/99nict

ENV PYTHONDONTWRITEBYTECODE=1
WORKDIR /work
