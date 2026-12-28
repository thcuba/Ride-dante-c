#!/usr/bin/env bash
set -euo pipefail

# Installa i soli strumenti di build necessari a compilare dai sorgenti pinned
# i 10 moduli open source usati da CLI Dante Activator (Linux x86_64):
# https://www.audinate.com/legal/software-licensing/cli-dante-activator-linux-x86_64-open-source-licenses/
# I moduli (asio, Boost, cURL, jansson, jsoncpp, libsodium, mDNSResponder,
# OpenSSL, WebSocket++, zlib) NON vengono presi dai pacchetti -dev di sistema:
# cpp/scripts/build-activator-deps.sh li scarica, verifica con SHA-256 e
# compila staticamente in cpp/build/.deps/prefix.

sudo apt-get update
sudo apt-get install -y \
  build-essential \
  cmake \
  ninja-build \
  perl \
  pkg-config \
  curl \
  ca-certificates \
  tar

echo "Strumenti di build installati. Ora esegui: make -C cpp deps && make -C cpp test"
