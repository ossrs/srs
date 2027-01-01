ARG ARCH
ARG IMAGE=ossrs/srs:ubuntu26
FROM ${ARCH}${IMAGE} AS build

ARG CONFARGS
ARG MAKEARGS
ARG INSTALLDEPENDS
ARG BUILDPLATFORM
ARG TARGETPLATFORM
ARG SRS_AUTO_PACKAGER
RUN echo "BUILDPLATFORM: $BUILDPLATFORM, TARGETPLATFORM: $TARGETPLATFORM, PACKAGER: ${#SRS_AUTO_PACKAGER}, CONFARGS: ${CONFARGS}, MAKEARGS: ${MAKEARGS}, INSTALLDEPENDS: ${INSTALLDEPENDS}"

# https://serverfault.com/questions/949991/how-to-install-tzdata-on-an-ubuntu-docker-image
ENV DEBIAN_FRONTEND=noninteractive

# To use if in RUN, see https://github.com/moby/moby/issues/7281#issuecomment-389440503
SHELL ["/bin/bash", "-c"]

# Install depends tools.
RUN if [ "$INSTALLDEPENDS" != "NO" ]; then \
        apt-get update && apt-get install -y --no-install-recommends \
            gcc make g++ patch unzip perl git libasan8; \
        rm -rf /var/lib/apt/lists/*; \
    fi

# Copy source code to docker.
COPY . /srs
WORKDIR /srs/trunk

# Build and install SRS against FFmpeg 7.1.6 LTS from the Ubuntu 26.04 dev image.
RUN ./configure --sys-ffmpeg=on --extra-flags=-I/usr/local/include --extra-ldflags=-L/usr/local/lib ${CONFARGS} \
    && make ${MAKEARGS} && make install

############################################################
# dist
############################################################
FROM ${ARCH}ubuntu:26.04 AS dist

ARG BUILDPLATFORM
ARG TARGETPLATFORM
RUN echo "BUILDPLATFORM: $BUILDPLATFORM, TARGETPLATFORM: $TARGETPLATFORM"

# Expose ports for streaming @see https://github.com/ossrs/srs#ports
EXPOSE 1935 1985 8080 5060 9000 8000/udp 10080/udp

# Runtime libraries for FFmpeg 7.1.6 LTS and SRS.
RUN apt-get update && apt-get install -y --no-install-recommends \
    libstdc++6 libopus0 libmp3lame0 \
    && rm -rf /var/lib/apt/lists/*
COPY --from=build /usr/local/bin/ffmpeg /usr/local/bin/ffmpeg
COPY --from=build /usr/local/bin/ffprobe /usr/local/bin/ffprobe
COPY --from=build /usr/local/lib /usr/local/lib
COPY --from=build /usr/local/share/doc/ffmpeg /usr/local/share/doc/ffmpeg
COPY --from=build /usr/local/share/doc/x264 /usr/local/share/doc/x264
COPY --from=build /usr/local/srs /usr/local/srs

# Test the version of binaries.
RUN ldconfig && \
    ldd /usr/local/bin/ffmpeg && \
    /usr/local/bin/ffmpeg -version && \
    ffmpeg_version=$(/usr/local/bin/ffmpeg -version | head -n 1) && \
    echo "${ffmpeg_version}" | grep -q "ffmpeg version 7.1.6" && \
    ! /usr/local/bin/ffmpeg -L 2>/dev/null | grep "nonfree parts compiled in" >/dev/null && \
    /usr/local/bin/ffmpeg -L 2>/dev/null | grep "GNU General Public License" >/dev/null && \
    /usr/local/bin/ffmpeg -hide_banner -encoders 2>/dev/null | grep "libx264" >/dev/null && \
    ldd /usr/local/srs/objs/srs && \
    ldd /usr/local/srs/objs/srs | grep -q "libavcodec.so.61" && \
    mkdir -p /usr/local/srs/objs/ffmpeg/bin && \
    ln -sf /usr/local/bin/ffmpeg /usr/local/srs/objs/ffmpeg/bin/ffmpeg

# Default workdir and command.
WORKDIR /usr/local/srs
ENV SRS_DAEMON=off SRS_IN_DOCKER=on
CMD ["./objs/srs", "-c", "conf/docker.conf"]
