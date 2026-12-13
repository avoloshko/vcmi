# Build environment for VCMI on Kindle (32-bit ARM hard-float, glibc): see
# install-deps.sh. kindle/build.sh builds it (as vcmi-kindle-build).
FROM debian:trixie
COPY install-deps.sh /tmp/install-deps.sh
RUN sh /tmp/install-deps.sh && rm /tmp/install-deps.sh
