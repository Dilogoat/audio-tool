# roomtone web app: the C++ engine (CLI only, no GUI) with speech-to-text, plus a small
# Node server with no npm dependencies. Build from the repository root:
#   docker build -f web/Dockerfile -t roomtone-app .
FROM node:24-trixie-slim AS engine
RUN apt-get update && apt-get install -y --no-install-recommends \
      g++ cmake ninja-build pkg-config git ca-certificates curl \
      libsndfile1-dev libfftw3-dev libeigen3-dev nlohmann-json3-dev catch2 \
    && rm -rf /var/lib/apt/lists/*
# whisper.cpp, the same release the desktop build gets from vcpkg. Static, no OpenMP,
# AVX2/FMA (the Hetzner CPU has both; -march=native would tie it to the build machine).
RUN git clone --depth 1 --branch v1.8.6 https://github.com/ggml-org/whisper.cpp /whisper \
    && cmake -S /whisper -B /whisper/build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF \
       -DWHISPER_BUILD_EXAMPLES=OFF -DWHISPER_BUILD_TESTS=OFF -DWHISPER_BUILD_SERVER=OFF \
       -DGGML_NATIVE=OFF -DGGML_AVX=ON -DGGML_AVX2=ON -DGGML_FMA=ON -DGGML_F16C=ON -DGGML_OPENMP=OFF \
    && cmake --build /whisper/build && cmake --install /whisper/build --prefix /usr/local \
    && rm -rf /whisper
# English base model (148 MB), pinned by checksum.
RUN curl -fsSL -o /ggml-base.en.bin \
      https://huggingface.co/ggerganov/whisper.cpp/resolve/5359861c739e955e79d9a303bcbc70fb988958b1/ggml-base.en.bin \
    && echo "a03779c86df3323075f5e796cb2ce5029f00ec8869eee3fdfb897afe36c6d002  /ggml-base.en.bin" | sha256sum -c -
WORKDIR /src
COPY CMakeLists.txt ./
COPY src ./src
COPY tests/unit ./tests/unit
RUN cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DAUDIO_TOOL_GUI=OFF \
    && cmake --build build
# A failing engine test fails the image.
RUN AUDIO_TOOL_WHISPER_MODEL=/ggml-base.en.bin ./build/audio_tests

FROM node:24-trixie-slim
RUN apt-get update && apt-get install -y --no-install-recommends libsndfile1 libfftw3-double3 \
    && rm -rf /var/lib/apt/lists/*
COPY --from=engine /src/build/audio_tool_cli /usr/local/bin/audio_tool_cli
COPY --from=engine /ggml-base.en.bin /models/ggml-base.en.bin
WORKDIR /app
COPY web/package.json ./
COPY web/src ./src
COPY web/public ./public
COPY docs/assets/fonts ./public/fonts
COPY docs/favicon.svg ./public/favicon.svg
RUN mkdir /data && chown node:node /data
USER node
ENV NODE_ENV=production PORT=8080 DATA_DIR=/data ENGINE_PATH=/usr/local/bin/audio_tool_cli \
    WHISPER_MODEL=/models/ggml-base.en.bin
VOLUME /data
EXPOSE 8080
HEALTHCHECK --interval=30s --timeout=5s --start-period=5s \
  CMD ["node", "-e", "fetch('http://127.0.0.1:8080/api/health').then(r=>process.exit(r.ok?0:1),()=>process.exit(1))"]
CMD ["node", "src/server.js"]
