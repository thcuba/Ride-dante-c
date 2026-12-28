#!/usr/bin/env bash
set -euo pipefail

# Installa tutti i pacchetti -dev Debian/Ubuntu x86_64 corrispondenti ai moduli
# open source usati da CLI Dante Activator (Linux x86_64):
# https://www.audinate.com/legal/software-licensing/cli-dante-activator-linux-x86_64-open-source-licenses/

sudo apt-get update
sudo apt-get install -y \
  build-essential \
  cmake \
  pkg-config \
  libasio-dev \
  libboost-system-dev \
  libcurl4-openssl-dev \
  libjansson-dev \
  libjsoncpp-dev \
  libsodium-dev \
  libavahi-compat-libdnssd-dev \
  libssl-dev \
  libwebsocketpp-dev \
  zlib1g-dev

echo "Dipendenze installate. Ricompila con: make -C cpp clean && make -C cpp"
