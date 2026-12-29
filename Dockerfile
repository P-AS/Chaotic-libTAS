# Image with Chaotic libTAS, Ruffle (Flash player) and PCem (PC emulator)
#
# Available build-args:
# - RUFFLE_VERSION
# - PCEM_VERSION
# - LIBTAS_VERSION
# These can be tags, commits, or branches. The default branch is used if not set

FROM debian:13 AS ruffle-builder

  # Dependencies
    RUN apt-get update && apt-get install -y --no-install-recommends \
          ca-certificates \
          curl \
          default-jre-headless \
          g++ \
          git \
          libasound2-dev \
          libfontconfig-dev \
          libfreetype-dev \
          libssl-dev \
          libudev-dev \
          make \
          pkg-config
    RUN curl -sSf https://sh.rustup.rs | sh -s -- -y --profile minimal
    ENV PATH="/root/.cargo/bin:${PATH}"

  # Install
    ARG RUFFLE_VERSION=""
    RUN git clone https://github.com/ruffle-rs/ruffle.git /root/src/ruffle
    WORKDIR /root/src/ruffle
    RUN git checkout $RUFFLE_VERSION
    RUN cargo build --release --package=ruffle_desktop


FROM debian:13 AS pcem-builder

  # Dependencies
    RUN apt-get update && apt-get install -y --no-install-recommends \
          autoconf \
          automake \
          build-essential \
          ca-certificates \
          git \
          libopenal-dev \
          libsdl2-dev \
          libwxgtk3.2-dev \
          pkg-config

  # Install
    ARG PCEM_VERSION=""
    RUN git clone https://github.com/TASEmulators/pcem.git /root/src/pcem
    WORKDIR /root/src/pcem
    RUN git checkout $PCEM_VERSION
    # This variable conflicts with the pause() function of recent glibc headers
    RUN sed -i 's/\bpause\b/pcem_pause/g' src/wx-sdl2*.[ch] src/wx-config.c
    RUN autoreconf -i && ./configure --enable-release-build && make


FROM debian:13 AS libtas-builder

  # Dependencies. The 32-bit library is only built on amd64
    RUN if [ "$(dpkg --print-architecture)" = amd64 ]; then \
          dpkg --add-architecture i386; \
          i386="g++-multilib libx11-dev:i386 libx11-xcb-dev:i386 libxcb-randr0-dev:i386 libasound2-dev:i386 libavutil-dev:i386 libswresample-dev:i386 libswscale-dev:i386"; \
        fi; \
        apt-get update && apt-get install -y --no-install-recommends \
          build-essential \
          ca-certificates \
          devscripts \
          equivs \
          git \
          $i386

  # Install. The other dependencies are the ones of the deb packages
    ARG LIBTAS_VERSION=""
    RUN git clone https://github.com/P-AS/Chaotic-libTAS.git /root/src/Chaotic-libTAS
    WORKDIR /root/src/Chaotic-libTAS
    RUN git checkout $LIBTAS_VERSION
    RUN mk-build-deps --install --remove --tool "apt-get -y --no-install-recommends" debian/control
    RUN DEB_BUILD_OPTIONS=noautodbgsym dpkg-buildpackage --no-sign -b
    RUN mkdir /debs && mv ../*.deb /debs


FROM debian:13-slim

  COPY --from=libtas-builder /debs /debs

  # The packages of Chaotic libTAS install what it needs, except the 32-bit libraries
  RUN if [ "$(dpkg --print-architecture)" = amd64 ]; then \
        dpkg --add-architecture i386; \
        i386="libstdc++6:i386 libx11-6:i386 libx11-xcb1:i386 libxcb-randr0:i386 libasound2t64:i386 libavutil59:i386 libswresample5:i386 libswscale8:i386 libgl1:i386 libgl1-mesa-dri:i386"; \
      fi; \
      apt-get update && apt-get install -y --no-install-recommends \
  # Chaotic libTAS
        /debs/*.deb \
        fonts-liberation \
        libegl1 \
        libgl1 \
        libgl1-mesa-dri \
        $i386 \
  # pcem
        libopenal1 \
        libsdl2-2.0-0 \
        libwxgtk3.2-1t64 \
  # ruffle
        libasound2t64 \
        libfontconfig1 \
        libssl3t64 \
        libudev1 \
  # util
        xauth \
        xvfb && \
      rm -rf /debs /var/lib/apt/lists/*

  # Otherwise, Chaotic-libTAS won't start
  RUN mkdir -p /root/.config /root/.local/share

  COPY --from=pcem-builder /root/src/pcem/pcem /usr/local/bin/pcem
  COPY --from=ruffle-builder /root/src/ruffle/target/release/ruffle_desktop /usr/local/bin/ruffle

  # run
    CMD ["bash"]
