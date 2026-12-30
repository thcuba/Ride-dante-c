#!/usr/bin/env bash
# Builds, from pinned and SHA-256 verified upstream sources, the 10 open-source
# modules listed by Audinate for "CLI Dante Activator (Linux x86_64)":
# https://www.audinate.com/legal/software-licensing/cli-dante-activator-linux-x86_64-open-source-licenses/
#
# Everything is installed as static libraries / headers under DEPS_PREFIX
# (default: cpp/build/.deps/prefix). No system -dev package is used.
#
# Usage:
#   cpp/scripts/build-activator-deps.sh [--check] [--force] [--help]
#
# Environment overrides:
#   DEPS_DIR          cache/work root (default: cpp/build/.deps)
#   DEPS_PREFIX       install prefix   (default: $DEPS_DIR/prefix)
#   DEPS_TARBALL_DIR  optional mirror directory with pre-downloaded tarballs
#                     (still SHA-256 verified before use)
#   JOBS              parallel build jobs (default: nproc)
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CPP_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
DEPS_DIR="${DEPS_DIR:-$CPP_DIR/build/.deps}"
PREFIX="${DEPS_PREFIX:-$DEPS_DIR/prefix}"
TARBALL_DIR="${DEPS_TARBALL_DIR:-$DEPS_DIR/tarballs}"
WORK_DIR="$DEPS_DIR/work"
STAMP_DIR="$PREFIX/.stamps"
JOBS="${JOBS:-$( (command -v nproc >/dev/null 2>&1 && nproc) || echo 2 )}"

MODE="build"
FORCE=0
for arg in "$@"; do
  case "$arg" in
    --check) MODE="check" ;;
    --force) FORCE=1 ;;
    -h|--help)
      sed -n '2,20p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
      exit 0
      ;;
    *)
      echo "Opzione non riconosciuta: $arg" >&2
      exit 2
      ;;
  esac
done

log() { printf '[dante-deps] %s\n' "$*"; }
die() { printf '[dante-deps] ERRORE: %s\n' "$*" >&2; exit 1; }

# ---------------------------------------------------------------------------
# Pinned modules: id|version|tarball|sha256|url
# ---------------------------------------------------------------------------
MODULES=(
  "asio|1.18.1|asio.tar.gz|39c721b987b7a0d2fe2aee64310bd128cd8cc10f43481604d18cb2d8b342fd40|https://github.com/chriskohlhoff/asio/archive/refs/tags/asio-1-18-1.tar.gz"
  "boost|1.83.0|boost.tar.gz|c0685b68dd44cc46574cce86c4e17c0f611b15e195be9848dfd0769a0a207628|https://archives.boost.io/release/1.83.0/source/boost_1_83_0.tar.gz"
  "curl|8.8.0|curl.tar.gz|77c0e1cd35ab5b45b659645a93b46d660224d0024f1185e8a95cdb27ae3d787d|https://github.com/curl/curl/releases/download/curl-8_8_0/curl-8.8.0.tar.gz"
  "jansson|2.13.1|jansson.tar.gz|f4f377da17b10201a60c1108613e78ee15df6b12016b116b6de42209f47a474f|https://github.com/akheron/jansson/releases/download/v2.13.1/jansson-2.13.1.tar.gz"
  "jsoncpp|1.9.5|jsoncpp.tar.gz|f409856e5920c18d0c2fb85276e24ee607d2a09b5e7d5f0a371368903c275da2|https://github.com/open-source-parsers/jsoncpp/archive/refs/tags/1.9.5.tar.gz"
  "libsodium|1.0.19|libsodium.tar.gz|018d79fe0a045cca07331d37bd0cb57b2e838c51bc48fd837a1472e50068bbea|https://github.com/jedisct1/libsodium/releases/download/1.0.19-RELEASE/libsodium-1.0.19.tar.gz"
  "mdnsresponder|379.27.1|mdns.tar.gz|b2abe11a181c565fa3af57853cd5b054e3bf9ea5b1df528cee674ce65e80cd32|https://github.com/apple-oss-distributions/mDNSResponder/archive/refs/tags/mDNSResponder-379.27.1.tar.gz"
  "openssl|3.3.1|openssl.tar.gz|777cd596284c883375a2a7a11bf5d2786fc5413255efab20c50d6ffe6d020b7e|https://github.com/openssl/openssl/releases/download/openssl-3.3.1/openssl-3.3.1.tar.gz"
  "websocketpp|0.8.2|websocketpp.tar.gz|6ce889d85ecdc2d8fa07408d6787e7352510750daa66b5ad44aacb47bea76755|https://github.com/zaphoyd/websocketpp/archive/refs/tags/0.8.2.tar.gz"
  "zlib|1.2.11|zlib.tar.gz|629380c90a77b964d896ed37163f5c3a34f6e6d897311f1df2a7016355c45eff|https://github.com/madler/zlib/archive/refs/tags/v1.2.11.tar.gz"
)

sha256_of() {
  if command -v sha256sum >/dev/null 2>&1; then
    sha256sum "$1" | awk '{print $1}'
  elif command -v shasum >/dev/null 2>&1; then
    shasum -a 256 "$1" | awk '{print $1}'
  else
    die "sha256sum/shasum non disponibili: impossibile verificare l'integrita' dei sorgenti."
  fi
}

fetch_tarball() {
  local file="$1" expected="$2" url="$3"
  local target="$TARBALL_DIR/$file"
  mkdir -p "$TARBALL_DIR"
  if [ -f "$target" ]; then
    local actual
    actual="$(sha256_of "$target")"
    if [ "$actual" = "$expected" ]; then
      log "cache OK  $file  sha256=$actual"
      return 0
    fi
    log "hash non corrispondente per $file in cache: riscarico."
    rm -f "$target"
  fi
  [ "$MODE" = "check" ] && { log "MANCANTE  $file (atteso sha256=$expected)"; return 1; }
  local tmp="$target.part"
  rm -f "$tmp"
  # Any tarball can be pre-seeded from DEPS_TARBALL_DIR (e.g. an offline
  # mirror); it is still SHA-256 verified before use.
  local pre="${DEPS_TARBALL_DIR:-}/$file"
  if [ -n "${DEPS_TARBALL_DIR:-}" ] && [ -f "$pre" ]; then
    log "copia $file da DEPS_TARBALL_DIR"
    cp -f "$pre" "$tmp"
  else
    log "download $file <- $url"
    if command -v curl >/dev/null 2>&1; then
      curl -fL --retry 3 --retry-delay 2 -o "$tmp" "$url"
    elif command -v wget >/dev/null 2>&1; then
      wget -O "$tmp" "$url"
    else
      die "curl o wget richiesti per scaricare $url"
    fi
  fi
  local actual
  actual="$(sha256_of "$tmp")"
  if [ "$actual" != "$expected" ]; then
    rm -f "$tmp"
    die "SHA-256 non valido per $file: atteso $expected, ottenuto $actual"
  fi
  mv "$tmp" "$target"
  log "verificato $file  sha256=$actual"
}

require_tools() {
  local missing=()
  for tool in "$@"; do
    command -v "$tool" >/dev/null 2>&1 || missing+=("$tool")
  done
  if [ "${#missing[@]}" -gt 0 ]; then
    die "strumenti mancanti: ${missing[*]}. Su Debian/Ubuntu: sudo apt-get install build-essential cmake ninja-build perl curl ca-certificates"
  fi
}

extract_tarball() {
  local file="$1" dest="$2" root="$3"
  local tarball="$TARBALL_DIR/$file"
  if [ -d "$dest/$root" ] && [ -f "$dest/.extracted-$file" ]; then
    return 0
  fi
  rm -rf "$dest"
  mkdir -p "$dest"
  log "estrazione $file"
  tar -xzf "$tarball" -C "$dest"
  [ -d "$dest/$root" ] || die "directory radice '$root' non trovata dopo l'estrazione di $file"
  touch "$dest/.extracted-$file"
}

stamp_file() { printf '%s/.stamps/%s-%s.ok' "$PREFIX" "$1" "$2"; }

is_stamped() {
  local id="$1" version="$2"
  shift 2
  [ "$FORCE" = "1" ] && return 1
  [ -f "$(stamp_file "$id" "$version")" ] || return 1
  local path
  for path in "$@"; do
    [ -e "$path" ] || return 1
  done
  return 0
}

write_stamp() {
  local id="$1" version="$2"
  mkdir -p "$STAMP_DIR"
  printf 'version=%s\n' "$version" > "$(stamp_file "$id" "$version")"
}

build_headers() {
  local id="$1" version="$2" file="$3" root="$4" src_rel="$5" dst_rel="$6"
  local src="$WORK_DIR/$id/$root/$src_rel"
  local dst="$PREFIX/include/$dst_rel"
  if is_stamped "$id" "$version" "$dst"; then
    log "gia' installato $id $version"
    return 0
  fi
  fetch_tarball "$file" "$(module_field "$id" sha256)" "$(module_field "$id" url)"
  extract_tarball "$file" "$WORK_DIR/$id" "$root"
  [ -d "$src" ] || die "sorgente header non trovato: $src"
  mkdir -p "$PREFIX/include"
  if [ "$dst_rel" = "boost" ]; then
    # Copy the boost/ tree into the shared include directory without touching
    # any other module's headers.
    mkdir -p "$PREFIX/include/boost"
    cp -a "$src/." "$PREFIX/include/boost/"
  elif [ "$dst_rel" = "asio" ]; then
    # asio/include contains both the asio/ directory and the top-level asio.hpp header.
    rm -rf "$PREFIX/include/asio" "$PREFIX/include/asio.hpp"
    cp -a "$src/asio" "$PREFIX/include/asio"
    cp -a "$src/asio.hpp" "$PREFIX/include/asio.hpp"
  else
    rm -rf "$dst"
    mkdir -p "$(dirname "$dst")"
    cp -a "$src" "$dst"
  fi
  write_stamp "$id" "$version"
  log "installato $id $version -> $dst"
}

module_field() {
  local id="$1" field="$2" entry
  for entry in "${MODULES[@]}"; do
    IFS='|' read -r m_id m_ver m_file m_sha m_url <<<"$entry"
    if [ "$m_id" = "$id" ]; then
      case "$field" in
        version) printf '%s' "$m_ver" ;;
        file) printf '%s' "$m_file" ;;
        sha256) printf '%s' "$m_sha" ;;
        url) printf '%s' "$m_url" ;;
      esac
      return 0
    fi
  done
  die "modulo sconosciuto: $id"
}

# Upstream CMakeLists of jansson 2.13.1 / jsoncpp 1.9.5 declare a
# cmake_minimum_required() below 3.5, which CMake >= 4 rejects outright.
# Pinning the policy floor to 3.5 keeps the pinned sources untouched and lets
# both CMake 3.x (flag ignored) and CMake 4.x configure them.
CMAKE_POLICY_FLOOR=3.5

cmake_build() {
  local src="$1" bld="$2"
  shift 2
  rm -rf "$bld"
  cmake -S "$src" -B "$bld" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$PREFIX" \
    -DCMAKE_INSTALL_LIBDIR=lib \
    -DCMAKE_INSTALL_INCLUDEDIR=include \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
    -DCMAKE_POLICY_VERSION_MINIMUM="$CMAKE_POLICY_FLOOR" \
    "$@"
  [ -f "$bld/CMakeCache.txt" ] || die "configurazione CMake fallita per $src"
  cmake --build "$bld" --parallel "$JOBS"
  cmake --install "$bld"
}

build_openssl() {
  local ver; ver="$(module_field openssl version)"
  if is_stamped openssl "$ver" "$PREFIX/lib/libssl.a" "$PREFIX/lib/libcrypto.a" "$PREFIX/include/openssl/evp.h" "$PREFIX/include/openssl/opensslv.h"; then
    log "gia' installato openssl $ver"; return 0
  fi
  fetch_tarball openssl.tar.gz "$(module_field openssl sha256)" "$(module_field openssl url)"
  extract_tarball openssl.tar.gz "$WORK_DIR/openssl" "openssl-$ver"
  local src="$WORK_DIR/openssl/openssl-$ver"
  rm -f "$src"/libssl.a "$src"/libcrypto.a
  (
    cd "$src"
    ./Configure linux-x86_64 \
      --prefix="$PREFIX" \
      --openssldir="$PREFIX/ssl" \
      --libdir=lib \
      no-shared no-tests no-docs -fPIC
    make -j"$JOBS" build_libs
    make install_dev
  )
  write_stamp openssl "$ver"
  log "installato openssl $ver"
}

build_zlib() {
  local ver; ver="$(module_field zlib version)"
  if is_stamped zlib "$ver" "$PREFIX/lib/libz.a" "$PREFIX/include/zlib.h" "$PREFIX/include/zconf.h"; then
    log "gia' installato zlib $ver"; return 0
  fi
  fetch_tarball zlib.tar.gz "$(module_field zlib sha256)" "$(module_field zlib url)"
  extract_tarball zlib.tar.gz "$WORK_DIR/zlib" "zlib-$ver"
  local src="$WORK_DIR/zlib/zlib-$ver"
  (
    cd "$src"
    make distclean >/dev/null 2>&1 || true
    CFLAGS="-O2 -fPIC" ./configure --prefix="$PREFIX" --static
    make -j"$JOBS" libz.a
    make install
  )
  write_stamp zlib "$ver"
  log "installato zlib $ver"
}

build_libsodium() {
  local ver; ver="$(module_field libsodium version)"
  if is_stamped libsodium "$ver" "$PREFIX/lib/libsodium.a" "$PREFIX/include/sodium.h" "$PREFIX/include/sodium/version.h"; then
    log "gia' installato libsodium $ver"; return 0
  fi
  fetch_tarball libsodium.tar.gz "$(module_field libsodium sha256)" "$(module_field libsodium url)"
  extract_tarball libsodium.tar.gz "$WORK_DIR/libsodium" "libsodium-stable"
  local src="$WORK_DIR/libsodium/libsodium-stable"
  (
    cd "$src"
    make distclean >/dev/null 2>&1 || true
    ./configure --prefix="$PREFIX" --disable-shared --enable-static --with-pic
    make -j"$JOBS"
    make install
  )
  write_stamp libsodium "$ver"
  log "installato libsodium $ver"
}

build_jansson() {
  local ver; ver="$(module_field jansson version)"
  if is_stamped jansson "$ver" "$PREFIX/lib/libjansson.a" "$PREFIX/include/jansson.h" "$PREFIX/include/jansson_config.h"; then
    log "gia' installato jansson $ver"; return 0
  fi
  fetch_tarball jansson.tar.gz "$(module_field jansson sha256)" "$(module_field jansson url)"
  extract_tarball jansson.tar.gz "$WORK_DIR/jansson" "jansson-$ver"
  cmake_build "$WORK_DIR/jansson/jansson-$ver" "$WORK_DIR/jansson/build" \
    -DJANSSON_BUILD_SHARED_LIBS=OFF \
    -DJANSSON_EXAMPLES=OFF \
    -DJANSSON_BUILD_DOCS=OFF \
    -DJANSSON_WITHOUT_TESTS=ON \
    -DJANSSON_BUILD_MAN=OFF \
    -DJANSSON_INSTALL=ON
  write_stamp jansson "$ver"
  log "installato jansson $ver"
}

build_jsoncpp() {
  local ver; ver="$(module_field jsoncpp version)"
  if is_stamped jsoncpp "$ver" "$PREFIX/lib/libjsoncpp.a" "$PREFIX/include/json/json.h"; then
    log "gia' installato jsoncpp $ver"; return 0
  fi
  fetch_tarball jsoncpp.tar.gz "$(module_field jsoncpp sha256)" "$(module_field jsoncpp url)"
  extract_tarball jsoncpp.tar.gz "$WORK_DIR/jsoncpp" "jsoncpp-$ver"
  cmake_build "$WORK_DIR/jsoncpp/jsoncpp-$ver" "$WORK_DIR/jsoncpp/build" \
    -DBUILD_SHARED_LIBS=OFF \
    -DBUILD_STATIC_LIBS=ON \
    -DBUILD_OBJECT_LIBS=OFF \
    -DJSONCPP_WITH_TESTS=OFF \
    -DJSONCPP_WITH_POST_BUILD_UNITTEST=OFF \
    -DJSONCPP_WITH_EXAMPLE=OFF \
    -DJSONCPP_WITH_PKGCONFIG_SUPPORT=OFF \
    -DJSONCPP_WITH_CMAKE_PACKAGE=OFF \
    -DJSONCPP_WITH_STRICT_ISO=OFF
  write_stamp jsoncpp "$ver"
  log "installato jsoncpp $ver"
}

build_curl() {
  local ver; ver="$(module_field curl version)"
  if is_stamped curl "$ver" "$PREFIX/lib/libcurl.a" "$PREFIX/include/curl/curl.h"; then
    log "gia' installato curl $ver"; return 0
  fi
  fetch_tarball curl.tar.gz "$(module_field curl sha256)" "$(module_field curl url)"
  extract_tarball curl.tar.gz "$WORK_DIR/curl" "curl-$ver"
  cmake_build "$WORK_DIR/curl/curl-$ver" "$WORK_DIR/curl/build" \
    -DBUILD_CURL_EXE=OFF \
    -DBUILD_SHARED_LIBS=OFF \
    -DBUILD_STATIC_LIBS=ON \
    -DCURL_USE_OPENSSL=ON \
    -DOPENSSL_ROOT_DIR="$PREFIX" \
    -DOPENSSL_INCLUDE_DIR="$PREFIX/include" \
    -DOPENSSL_SSL_LIBRARY="$PREFIX/lib/libssl.a" \
    -DOPENSSL_CRYPTO_LIBRARY="$PREFIX/lib/libcrypto.a" \
    -DOPENSSL_USE_STATIC_LIBS=ON \
    -DZLIB_ROOT="$PREFIX" \
    -DZLIB_LIBRARY="$PREFIX/lib/libz.a" \
    -DZLIB_INCLUDE_DIR="$PREFIX/include" \
    -DCURL_BROTLI=OFF \
    -DCURL_ZSTD=OFF \
    -DUSE_NGHTTP2=OFF \
    -DUSE_LIBIDN2=OFF \
    -DCURL_USE_LIBPSL=OFF \
    -DCURL_USE_LIBSSH2=OFF \
    -DUSE_LIBRTMP=OFF \
    -DHTTP_ONLY=ON \
    -DBUILD_LIBCURL_DOCS=OFF \
    -DBUILD_MISC_DOCS=OFF \
    -DENABLE_CURL_MANUAL=OFF \
    -DBUILD_TESTING=OFF \
    -DBUILD_EXAMPLES=OFF \
    -DCURL_DISABLE_LDAP=ON \
    -DCURL_DISABLE_LDAPS=ON \
    -DCMAKE_PREFIX_PATH="$PREFIX"
  write_stamp curl "$ver"
  log "installato curl $ver"
}

build_mdnsresponder() {
  local ver; ver="$(module_field mdnsresponder version)"
  if is_stamped mdnsresponder "$ver" "$PREFIX/lib/libmdnsresponder_embedded.a" "$PREFIX/include/mdnsresponder/mDNSEmbeddedAPI.h" "$PREFIX/include/mdnsresponder/mDNSPosix.h"; then
    log "gia' installato mdnsresponder $ver"; return 0
  fi
  fetch_tarball mdns.tar.gz "$(module_field mdnsresponder sha256)" "$(module_field mdnsresponder url)"
  extract_tarball mdns.tar.gz "$WORK_DIR/mdnsresponder" "mDNSResponder-mDNSResponder-$ver"
  local src="$WORK_DIR/mdnsresponder/mDNSResponder-mDNSResponder-$ver"
  local bridge="$CPP_DIR/src/mdns_embedded_bridge.c"
  [ -f "$bridge" ] || die "bridge embedded mDNSResponder mancante: $bridge"
  local obj="$WORK_DIR/mdnsresponder/obj"
  rm -rf "$obj"; mkdir -p "$obj"
  local cflags=(
    -D_GNU_SOURCE -DHAVE_IPV6 -DNOT_HAVE_SA_LEN -DUSES_NETLINK -DHAVE_LINUX -DTARGET_OS_LINUX
    -DMDNS_DEBUGMSGS=0 -DNDEBUG -fno-strict-aliasing -fwrapv -Os -fPIC
    -I"$src/mDNSCore" -I"$src/mDNSShared" -I"$src/mDNSPosix"
  )
  # Embedded mDNSCore object set (same as upstream mDNSPosix/Makefile COMMONOBJ,
  # with paths as laid out in the upstream release tarball: mDNSCore/ contains
  # the core sources and mDNSShared/ the shared ones; there is no separate
  # mDNSDebug.c in the core). Daemon, IPC client stubs, examples and NSS
  # modules are intentionally excluded.
  local sources=(
    "mDNSPosix/mDNSPosix.c"
    "mDNSPosix/mDNSUNP.c"
    "mDNSShared/mDNSDebug.c"
    "mDNSShared/GenLinkedList.c"
    "mDNSCore/DNSDigest.c"
    "mDNSCore/uDNS.c"
    "mDNSCore/DNSCommon.c"
    "mDNSShared/PlatformCommon.c"
    "mDNSCore/CryptoAlg.c"
    "mDNSCore/mDNS.c"
  )
  local rel objfile
  for rel in "${sources[@]}"; do
    [ -f "$src/$rel" ] || die "sorgente mDNSResponder mancante: $src/$rel"
    objfile="$obj/$(basename "$rel" .c).o"
    cc -std=gnu11 -c "$src/$rel" -o "$objfile" "${cflags[@]}"
  done
  # DNSDigest.c bundles a private MD5 implementation (MD5_Init/Update/Final/
  # md5_block_*) for DNS TSIG digests. Those generic symbols collide with the
  # ones exported by the pinned OpenSSL libcrypto.a that this project links
  # statically as well, so the pinned source is compiled unchanged and only the
  # object's exported MD5 symbols are localized (hidden) in the archive.
  objcopy --localize-symbol=MD5_Init --localize-symbol=MD5_Update \
    --localize-symbol=MD5_Final --localize-symbol=MD5_Transform \
    --localize-symbol=md5_block_host_order --localize-symbol=md5_block_data_order \
    "$obj/DNSDigest.o"
  # In-repo C bridge (defines ProgramName and the single mDNS instance).
  cc -std=gnu11 -O2 -fPIC -I"$CPP_DIR/include" -I"$src/mDNSCore" -I"$src/mDNSShared" -I"$src/mDNSPosix" "${cflags[@]}" -c "$bridge" -o "$obj/mdns_embedded_bridge.o"
  mkdir -p "$PREFIX/lib" "$PREFIX/include/mdnsresponder"
  rm -f "$PREFIX/lib/libmdnsresponder_embedded.a"
  ar rcs "$PREFIX/lib/libmdnsresponder_embedded.a" "$obj"/*.o
  local h
  for h in "$src"/mDNSCore/*.h "$src"/mDNSShared/*.h "$src"/mDNSPosix/*.h; do
    cp -f "$h" "$PREFIX/include/mdnsresponder/"
  done
  write_stamp mdnsresponder "$ver"
  log "installato mdnsresponder $ver (core embedded, 10 oggetti C)"
}

# ---------------------------------------------------------------------------
# Main
# ---------------------------------------------------------------------------
mkdir -p "$TARBALL_DIR"
log "cache tarball: $TARBALL_DIR"
log "prefisso:      $PREFIX"

if [ "$MODE" = "check" ]; then
  failed=0
  for entry in "${MODULES[@]}"; do
    IFS='|' read -r id ver file sha url <<<"$entry"
    fetch_tarball "$file" "$sha" "$url" || failed=1
  done
  if [ "$failed" -ne 0 ]; then
    die "alcuni tarball mancanti o non validi in $TARBALL_DIR"
  fi
  log "tutti i 10 tarball pinned sono presenti e verificati."
  exit 0
fi

require_tools gcc g++ cc ar objcopy make cmake ninja perl tar "$(command -v sha256sum >/dev/null 2>&1 && echo sha256sum || echo shasum)"
command -v curl >/dev/null 2>&1 || command -v wget >/dev/null 2>&1 || die "curl o wget richiesti"

mkdir -p "$PREFIX/lib" "$PREFIX/include" "$WORK_DIR" "$STAMP_DIR"

# Header-only modules first (no compilation).
build_headers asio "$(module_field asio version)" asio.tar.gz asio-asio-1-18-1 asio/include asio
build_headers websocketpp "$(module_field websocketpp version)" websocketpp.tar.gz websocketpp-0.8.2 websocketpp websocketpp
build_headers boost "$(module_field boost version)" boost.tar.gz boost_1_83_0 boost boost

# Compiled static libraries: OpenSSL and zlib first (cURL depends on both).
build_openssl
build_zlib
build_libsodium
build_jansson
build_jsoncpp
build_curl
build_mdnsresponder

# ---------------------------------------------------------------------------
# Final verification of all required artifacts.
# ---------------------------------------------------------------------------
REQUIRED=(
  "$PREFIX/lib/libssl.a"
  "$PREFIX/lib/libcrypto.a"
  "$PREFIX/lib/libz.a"
  "$PREFIX/lib/libcurl.a"
  "$PREFIX/lib/libjansson.a"
  "$PREFIX/lib/libjsoncpp.a"
  "$PREFIX/lib/libsodium.a"
  "$PREFIX/lib/libmdnsresponder_embedded.a"
  "$PREFIX/include/openssl/evp.h"
  "$PREFIX/include/openssl/opensslv.h"
  "$PREFIX/include/curl/curl.h"
  "$PREFIX/include/jansson.h"
  "$PREFIX/include/jansson_config.h"
  "$PREFIX/include/json/json.h"
  "$PREFIX/include/sodium.h"
  "$PREFIX/include/sodium/version.h"
  "$PREFIX/include/zlib.h"
  "$PREFIX/include/asio.hpp"
  "$PREFIX/include/asio/version.hpp"
  "$PREFIX/include/websocketpp/version.hpp"
  "$PREFIX/include/websocketpp/sha1/sha1.hpp"
  "$PREFIX/include/websocketpp/base64/base64.hpp"
  "$PREFIX/include/boost/version.hpp"
  "$PREFIX/include/mdnsresponder/mDNSEmbeddedAPI.h"
  "$PREFIX/include/mdnsresponder/mDNSPosix.h"
)
missing=0
for path in "${REQUIRED[@]}"; do
  if [ ! -e "$path" ]; then
    log "ARTEFATTO MANCANTE: $path"
    missing=1
  fi
done
[ "$missing" -eq 0 ] || die "build dipendenze incompleta"
log "tutti i 10 moduli pinned sono stati compilati/installati in $PREFIX"
