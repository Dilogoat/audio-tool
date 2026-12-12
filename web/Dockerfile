# roomtone web app: the C++ engine (CLI only, no GUI, no whisper) plus a small
# Node server with no npm dependencies. Build from the repository root:
#   docker build -f web/Dockerfile -t roomtone-app .
FROM node:24-trixie-slim AS engine
RUN apt-get update && apt-get install -y --no-install-recommends \
      g++ cmake ninja-build pkg-config libsndfile1-dev libfftw3-dev libeigen3-dev nlohmann-json3-dev catch2 \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY CMakeLists.txt ./
COPY src ./src
COPY tests/unit ./tests/unit
RUN cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DAUDIO_TOOL_GUI=OFF -DAUDIO_TOOL_ASR=OFF \
    && cmake --build build
# A failing engine test fails the image.
RUN ./build/audio_tests

FROM node:24-trixie-slim
RUN apt-get update && apt-get install -y --no-install-recommends libsndfile1 libfftw3-double3 \
    && rm -rf /var/lib/apt/lists/*
COPY --from=engine /src/build/audio_tool_cli /usr/local/bin/audio_tool_cli
WORKDIR /app
COPY web/package.json ./
COPY web/src ./src
COPY web/public ./public
COPY docs/assets/fonts ./public/fonts
COPY docs/favicon.svg ./public/favicon.svg
RUN mkdir /data && chown node:node /data
USER node
ENV NODE_ENV=production PORT=8080 DATA_DIR=/data ENGINE_PATH=/usr/local/bin/audio_tool_cli
VOLUME /data
EXPOSE 8080
HEALTHCHECK --interval=30s --timeout=5s --start-period=5s \
  CMD ["node", "-e", "fetch('http://127.0.0.1:8080/api/health').then(r=>process.exit(r.ok?0:1),()=>process.exit(1))"]
CMD ["node", "src/server.js"]
