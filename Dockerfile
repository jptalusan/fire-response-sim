# One Dockerfile for every part of FIRE_response. Targets:
#   simulator-test  builds and runs the C++ unit tests
#   app             backend API and worker, with the simulator and ONNX Runtime inside
#   web             the React frontend served by nginx
#   osrm            the OSRM routing server with the road network baked in
# docker-compose.yml builds app, web and osrm.

ARG ROCKY_IMAGE=rockylinux/rockylinux:8.10@sha256:e8a49c5403b687db05d4d67333fa45808fbe74f36e683cec7abb1f7d0f2338c6

# Build tools on the same base as the runtime image, so the simulator links the
# same glibc it runs on. gcc-toolset-13 links its newer libstdc++ parts
# statically, so the binary runs on the system libstdc++.
FROM ${ROCKY_IMAGE} AS rocky-build
SHELL ["/bin/bash", "-o", "pipefail", "-c"]
RUN dnf install -y --allowerasing dnf-plugins-core gcc-toolset-13-gcc-c++ gcc-toolset-13-binutils make git \
        unzip bzip2 tar gzip findutils curl libcurl-devel python3.12 python3.12-pip ca-certificates \
    && dnf clean all \
    && python3.12 -m pip install --no-cache-dir cmake==3.31.6
ENV PATH=/opt/rh/gcc-toolset-13/root/usr/bin:$PATH

# ONNX Runtime from the official NuGet package, checked against a fixed hash.
FROM rocky-build AS ort
ARG ONNXRUNTIME_VERSION=1.22.1
ARG ONNXRUNTIME_NUPKG_SHA256=7b091e012dcfef2f9cc965f2252041101b1840c748ffbc1c18ba047bd6508b1c
RUN arch="$(uname -m)"; [ "$arch" = x86_64 ] || { echo "this build supports x86_64 only (got $arch)" >&2; exit 1; }
RUN curl -fsSL -o /tmp/ort.nupkg \
        "https://api.nuget.org/v3-flatcontainer/microsoft.ml.onnxruntime/${ONNXRUNTIME_VERSION}/microsoft.ml.onnxruntime.${ONNXRUNTIME_VERSION}.nupkg" \
    && echo "${ONNXRUNTIME_NUPKG_SHA256}  /tmp/ort.nupkg" | sha256sum -c - \
    && mkdir -p /opt/ort/include/onnxruntime /opt/ort/lib64 \
    && unzip -q -j /tmp/ort.nupkg 'build/native/include/*' -d /opt/ort/include/onnxruntime \
    && unzip -p /tmp/ort.nupkg runtimes/linux-x64/native/libonnxruntime.so \
        > "/opt/ort/lib64/libonnxruntime.so.${ONNXRUNTIME_VERSION}" \
    && ln -s "libonnxruntime.so.${ONNXRUNTIME_VERSION}" /opt/ort/lib64/libonnxruntime.so.1 \
    && ln -s libonnxruntime.so.1 /opt/ort/lib64/libonnxruntime.so \
    && rm /tmp/ort.nupkg
RUN lib="/opt/ort/lib64/libonnxruntime.so.${ONNXRUNTIME_VERSION}" \
    && { grep -qa "VERS_${ONNXRUNTIME_VERSION}" "$lib" \
         || { echo "ORT library has no VERS_${ONNXRUNTIME_VERSION} symbols: $lib" >&2; exit 1; }; } \
    && { readelf -d "$lib" | grep -q 'SONAME.*\[libonnxruntime\.so\.1\]' \
         || { echo "ORT library SONAME is not libonnxruntime.so.1: $lib" >&2; exit 1; }; }

# Boost built from source and linked statically (RHEL 8's Boost 1.66 cannot build the simulator).
FROM rocky-build AS boost
ARG BOOST_VERSION=1.89.0
ARG BOOST_SHA256=85a33fa22621b4f314f8e85e1a5e2a9363d22e4f4992925d4bb3bc631b5a0c7a
WORKDIR /tmp/boost
RUN v="${BOOST_VERSION//./_}" \
    && curl -fsSL -o boost.tar.bz2 "https://archives.boost.io/release/${BOOST_VERSION}/source/boost_${v}.tar.bz2" \
    && echo "${BOOST_SHA256}  boost.tar.bz2" | sha256sum -c - \
    && tar -xjf boost.tar.bz2 && cd "boost_${v}" \
    && ./bootstrap.sh --with-toolset=gcc \
        --with-libraries=atomic,chrono,container,date_time,exception,filesystem,thread --prefix=/opt/boost \
    && ./b2 -j"$(nproc)" -d0 link=static runtime-link=shared threading=multi variant=release cxxflags=-fPIC install \
    && cd / && rm -rf /tmp/boost

# The simulator. SIMULATOR_BUILD_TYPE=Release builds with -O2, Debug with -g -O0.
FROM rocky-build AS simulator
ARG SIMULATOR_BUILD_TYPE=Debug
ARG ONNXRUNTIME_VERSION=1.22.1
WORKDIR /src
COPY --from=boost /opt/boost /opt/boost
COPY --from=ort /opt/ort/include external/onnxruntime/usr/local/include
COPY --from=ort /opt/ort/lib64 external/onnxruntime/usr/local/lib64
COPY simulator/ ./
RUN cmake -S . -B build -DCMAKE_BUILD_TYPE="${SIMULATOR_BUILD_TYPE}" -DBOOST_ROOT=/opt/boost -DBoost_NO_SYSTEM_PATHS=ON \
    && cmake --build build -j"$(nproc)" --target fire_simulator
RUN bin=build/src/fire_simulator \
    && { grep -qa "VERS_${ONNXRUNTIME_VERSION}" "$bin" \
         || { echo "$bin does not reference ONNX Runtime VERS_${ONNXRUNTIME_VERSION}" >&2; exit 1; }; } \
    && { ! ldd "$bin" | grep libboost \
         || { echo "$bin links Boost dynamically; expected static Boost" >&2; exit 1; }; }

FROM simulator AS simulator-test
RUN cmake --build build -j"$(nproc)" --target unit_tests && cd build && ctest --output-on-failure

# The frontend, built to call the API on the same origin (nginx proxies it).
FROM node:22.23-bookworm-slim@sha256:be979e5523c76fa4d5ca4ebd3099078f220aa47ec39c48ad5b5df9314debd6eb AS frontend
WORKDIR /src
COPY frontend/package.json frontend/package-lock.json ./
RUN npm ci --no-audit --no-fund
COPY frontend/ ./
RUN VITE_API_BASE=same-origin npm run build

# Backend API and worker. Python packages come from the locked versions in uv.lock.
FROM ${ROCKY_IMAGE} AS app
SHELL ["/bin/bash", "-o", "pipefail", "-c"]
RUN dnf install -y python3.12 && dnf clean all
COPY --from=ghcr.io/astral-sh/uv:0.8.15@sha256:a5727064a0de127bdb7c9d3c1383f3a9ac307d9f2d8a391edc7896c54289ced0 /uv /usr/local/bin/uv
ENV UV_PROJECT_ENVIRONMENT=/opt/fire/venv UV_PYTHON=python3.12 UV_PYTHON_DOWNLOADS=never UV_LINK_MODE=copy
WORKDIR /opt/fire/src
COPY backend/pyproject.toml backend/uv.lock ./
RUN uv sync --frozen --no-install-project
COPY backend/src ./src
RUN uv sync --frozen --no-editable
COPY --from=ort /opt/ort/lib64/ /opt/fire/lib/
COPY --from=simulator /src/build/src/fire_simulator /opt/fire/bin/fire_simulator
ENV PATH=/opt/fire/venv/bin:$PATH LD_LIBRARY_PATH=/opt/fire/lib PYTHONUNBUFFERED=1
RUN bin=/opt/fire/bin/fire_simulator \
    && { ! ldd -r "$bin" 2>&1 | grep 'not found' \
         || { echo "$bin has unresolved libraries or symbols (see above)" >&2; exit 1; }; } \
    && { ldd "$bin" | grep -q 'libonnxruntime\.so\.1 => /opt/fire/lib/' \
         || { echo "$bin does not load libonnxruntime.so.1 from /opt/fire/lib" >&2; exit 1; }; } \
    && "$bin" --help > /dev/null
WORKDIR /app
EXPOSE 8000
CMD ["uvicorn", "backend.main:app", "--host", "0.0.0.0", "--port", "8000"]

FROM nginx:1.28-alpine@sha256:a8b39bd9cf0f83869a2162827a0caf6137ddf759d50a171451b335cecc87d236 AS web
COPY --from=frontend /src/build /usr/share/nginx/html
COPY web/nginx.conf /etc/nginx/conf.d/default.conf

# OSRM with the road network from OSRM_PBF_URL.
FROM linusmotu/osrm-more-alt-linux@sha256:b3e0f55e2bd288eba1928343efabacbc8b60db2fdb59d759614a742ae01fbdaf AS osrm
ARG OSRM_PBF_URL
RUN test -n "$OSRM_PBF_URL" || { echo "OSRM_PBF_URL build arg is empty" >&2; exit 1; }
ADD ${OSRM_PBF_URL} /media/location_file.osm.pbf
COPY osrm/speeds.csv /media/speed_file.csv
COPY osrm/emergency.lua /opt/emergency.lua
RUN /usr/local/bin/osrm-extract -p /opt/emergency.lua /media/location_file.osm.pbf \
    && /usr/local/bin/osrm-partition /media/location_file.osrm \
    && /usr/local/bin/osrm-customize /media/location_file.osrm \
    && /usr/local/bin/osrm-contract /media/location_file.osrm --segment-speed-file /media/speed_file.csv
EXPOSE 8085
CMD ["/usr/local/bin/osrm-routed", "--port", "8085", "--algorithm", "mld", "--max-alternatives", "10", \
     "--max-matching-size", "10000", "--max-viaroute-size", "100", "--max-trip-size", "10000", \
     "--max-nearest-size", "10000", "--max-table-size", "10000", "/media/location_file.osrm"]
