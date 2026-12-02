# syntax=docker/dockerfile:1.7
# OpenSCAD commit image: builds the headless OpenSCAD library (OpenSCADLibInternal + svg) with
# ASan+UBSan and links libFuzzer harnesses (mayhem/harnesses/) against it.
FROM ghcr.io/savantenvs/base:20261023

ARG COMMIT
ARG REPO_URL
ARG SOURCE_DATE_EPOCH
ARG SANITIZER_FLAGS
ARG COVERAGE_FLAGS=
ARG MAYHEM_JOBS=

USER root
RUN [ -n "$SOURCE_DATE_EPOCH" ] && repro-sources-list.sh || true ; \
    apt-get update && apt-get install -yq --no-install-recommends \
      bison flex cmake ninja-build pkg-config gettext python3 \
      libboost-program-options-dev libboost-regex-dev libboost-system-dev \
      libcgal-dev libgmp-dev libmpfr-dev libeigen3-dev libdouble-conversion-dev \
      libglib2.0-dev libharfbuzz-dev libfreetype-dev libfontconfig-dev fonts-liberation \
      libxml2-dev libzip-dev lib3mf-dev libtbb-dev libcairo2-dev catch2 \
 && rm -rf /var/lib/apt/lists/*

# Upstream's git submodules (not part of the checkout's content) are fetched once at the exact
# commits upstream pins (`git ls-tree HEAD submodules/`) and installed as static, uninstrumented
# deps under /opt/toolchains/deps (SPEC §6.2 item 19); build.sh points CMake at them.
ARG CLIPPER2_SHA=c7f820f6a03fa91f189b866d27bf40dfe47abaa6
ARG CLIPPER2_TGZ_SHA256=399e712bd653a85e1507fbb02de8032d264e235a8e62e7028cee91f0490418b6
ARG MANIFOLD_SHA=32271a1a999ce721ffaf5ab10e9746ceeb696547
ARG MANIFOLD_TGZ_SHA256=742d68ebb4fa88fb8ba3dea8de2094829730b2d246c7f4f4ad7eac3314ac6c5f
ARG SANCMAKE_SHA=bcb1fc68616e9645ca5acea2992412606373ab04
ARG SANCMAKE_TGZ_SHA256=98f25152be7305263189e1167c7b65a79328b335d1cf4861f592318a36d031ae
RUN set -e; \
    fetch() { d=/opt/toolchains/deps/$1; mkdir -p "$d/src"; \
      curl -fsSL -o /tmp/dep.tgz "https://codeload.github.com/$2/tar.gz/$3"; \
      echo "$4  /tmp/dep.tgz" | sha256sum -c -; \
      tar -xzf /tmp/dep.tgz --strip-components=1 -C "$d/src"; rm -f /tmp/dep.tgz; }; \
    fetch sanitizers-cmake-${SANCMAKE_SHA} arsenm/sanitizers-cmake ${SANCMAKE_SHA} ${SANCMAKE_TGZ_SHA256}; \
    fetch clipper2-${CLIPPER2_SHA} PolyClipping/Clipper2 ${CLIPPER2_SHA} ${CLIPPER2_TGZ_SHA256}; \
    fetch manifold-${MANIFOLD_SHA} elalish/manifold ${MANIFOLD_SHA} ${MANIFOLD_TGZ_SHA256}; \
    C=/opt/toolchains/deps/clipper2-${CLIPPER2_SHA}; M=/opt/toolchains/deps/manifold-${MANIFOLD_SHA}; \
    cmake -S $C/src/CPP -B /tmp/b-clipper2 -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
      -DCMAKE_C_FLAGS="-g -gdwarf-3" -DCMAKE_CXX_FLAGS="-g -gdwarf-3" -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
      -DBUILD_SHARED_LIBS=OFF -DCLIPPER2_UTILS=OFF -DCLIPPER2_EXAMPLES=OFF -DCLIPPER2_TESTS=OFF \
      -DCMAKE_INSTALL_PREFIX=$C; \
    cmake --build /tmp/b-clipper2 -j"$(nproc)"; cmake --install /tmp/b-clipper2; \
    cmake -S $M/src -B /tmp/b-manifold -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
      -DCMAKE_C_FLAGS="-g -gdwarf-3" -DCMAKE_CXX_FLAGS="-g -gdwarf-3" -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
      -DBUILD_SHARED_LIBS=OFF -DMANIFOLD_TEST=OFF -DMANIFOLD_PAR=ON -DMANIFOLD_CROSS_SECTION=ON \
      -DMANIFOLD_PYBIND=OFF -DMANIFOLD_CBIND=OFF -DMANIFOLD_JSBIND=OFF -DMANIFOLD_EXPORT=OFF \
      -DFETCHCONTENT_FULLY_DISCONNECTED=ON -DCMAKE_PREFIX_PATH=$C -DCMAKE_INSTALL_PREFIX=$M; \
    cmake --build /tmp/b-manifold -j"$(nproc)"; cmake --install /tmp/b-manifold; \
    rm -rf /tmp/b-clipper2 /tmp/b-manifold; chmod -R a+rX /opt/toolchains/deps; \
    find /opt/toolchains/deps -name '*.so*' -print

USER mayhem
WORKDIR /mayhem
COPY --chown=2000:2000 . /mayhem

RUN if [ -x /opt/mayhem/ccache/prefill ]; then /opt/mayhem/ccache/prefill bash mayhem/build.sh; \
    else bash mayhem/build.sh; fi

RUN if [ -f mayhem/test.sh ]; then bash mayhem/test.sh; else echo "no mayhem/test.sh — repo ships no functional tests"; fi

LABEL org.opencontainers.image.source="${REPO_URL}" \
      org.opencontainers.image.revision="${COMMIT}" \
      rlenv.tier="commit" \
      rlenv.source_date_epoch="${SOURCE_DATE_EPOCH}" \
      rlenv.user="mayhem"

USER mayhem
WORKDIR /mayhem
