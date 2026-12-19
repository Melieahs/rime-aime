#!/bin/zsh
# Downloads the header dependencies needed to build the plugin:
#   .deps/librime  — librime 1.16.0 sources (headers only are used)
#   .deps/boost    — Boost 1.86.0 headers (for boost::signals2 / boost::unordered)
set -euo pipefail

ROOT="${0:A:h:h}"
DEPS="$ROOT/.deps"
RIME_TAG="1.16.0"
BOOST_VERSION="1.86.0"
BOOST_TARBALL="boost_1_86_0.tar.bz2"
BOOST_URL="https://archives.boost.io/release/${BOOST_VERSION}/source/${BOOST_TARBALL}"

mkdir -p "$DEPS"

if [[ ! -f "$DEPS/librime/src/rime/translator.h" ]]; then
  echo "==> fetching librime ${RIME_TAG}"
  rm -rf "$DEPS/librime"
  git clone --depth 1 --branch "${RIME_TAG}" \
    https://github.com/rime/librime.git "$DEPS/librime"
else
  echo "==> librime headers already present"
fi

if [[ ! -d "$DEPS/boost/boost" ]]; then
  echo "==> fetching Boost ${BOOST_VERSION} headers (~126 MB)"
  rm -rf "$DEPS/boost" "$DEPS/$BOOST_TARBALL"
  curl -fSL --retry 2 -o "$DEPS/$BOOST_TARBALL" "$BOOST_URL"
  mkdir -p "$DEPS/boost"
  tar -xjf "$DEPS/$BOOST_TARBALL" -C "$DEPS/boost" --strip-components=1 \
    "boost_1_86_0/boost"
  rm -f "$DEPS/$BOOST_TARBALL"
else
  echo "==> Boost headers already present"
fi

echo "deps ready: $DEPS"
