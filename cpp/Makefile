CXX      ?= g++
DEPS_DIR    ?= build/.deps
DEPS_PREFIX ?= $(DEPS_DIR)/prefix
BUILD_DIR   := build

# Official CLI Dante Activator (Linux x86_64) profile:
# all 10 modules are built from the pinned upstream sources listed in
# scripts/build-activator-deps.sh (SHA-256 verified) and linked statically.
# There is no system-header auto-detection, dlopen or built-in fallback.
ACTIVATOR_DEFS := \
	-DDANTE_HAVE_ASIO -DDANTE_HAVE_BOOST -DDANTE_HAVE_CURL -DDANTE_HAVE_JANSSON \
	-DDANTE_HAVE_JSONCPP -DDANTE_HAVE_LIBSODIUM -DDANTE_HAVE_DNSSD -DDANTE_HAVE_OPENSSL \
	-DDANTE_HAVE_WEBSOCKETPP -DDANTE_HAVE_ZLIB \
	-DASIO_ENABLE_BOOST -DASIO_DISABLE_BOOST_CHRONO -DCURL_STATICLIB -DDANTE_MDNSRESPONDER_VERSION=\"379.27.1\"

CXXFLAGS ?= -std=c++20 -O2 -Wall -Wextra -Wpedantic -pthread -Iinclude
CXXFLAGS += $(ACTIVATOR_DEFS) -isystem $(DEPS_PREFIX)/include

LDFLAGS ?=
LDFLAGS += -pthread

ACTIVATOR_LIBS := \
	-Wl,--start-group \
	$(DEPS_PREFIX)/lib/libcurl.a \
	$(DEPS_PREFIX)/lib/libssl.a \
	$(DEPS_PREFIX)/lib/libcrypto.a \
	$(DEPS_PREFIX)/lib/libz.a \
	$(DEPS_PREFIX)/lib/libjsoncpp.a \
	$(DEPS_PREFIX)/lib/libjansson.a \
	$(DEPS_PREFIX)/lib/libsodium.a \
	$(DEPS_PREFIX)/lib/libmdnsresponder_embedded.a \
	-Wl,--end-group -ldl

CORE_SRCS := \
	src/json.cpp \
	src/platform.cpp \
	src/udp_socket.cpp \
	src/wire.cpp \
	src/subnet_scanner.cpp \
	src/engine.cpp \
	src/update.cpp \
	src/activator_modules.cpp \
	src/audio_bridge.cpp \
	src/aes67_engine.cpp \
	src/vsoundcard_service.cpp \
	src/dante_service.cpp \
	src/http_server.cpp \
	src/api_handlers.cpp

CORE_OBJS := $(patsubst src/%.cpp,$(BUILD_DIR)/%.o,$(CORE_SRCS))

CONTROLLER_BIN := $(BUILD_DIR)/dante_control_linux
VSOUNDCARD_BIN := $(BUILD_DIR)/aes67_vsoundcard
TEST_BIN       := $(BUILD_DIR)/dante_tests

.PHONY: all deps deps-check test clean run-controller run-vsoundcard

all: $(CONTROLLER_BIN) $(VSOUNDCARD_BIN) $(TEST_BIN)

deps:
	DEPS_DIR="$(abspath $(DEPS_DIR))" DEPS_PREFIX="$(abspath $(DEPS_PREFIX))" bash scripts/build-activator-deps.sh

deps-check:
	DEPS_DIR="$(abspath $(DEPS_DIR))" DEPS_PREFIX="$(abspath $(DEPS_PREFIX))" bash scripts/build-activator-deps.sh --check

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/%.o: src/%.cpp | deps $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(CONTROLLER_BIN): $(CORE_OBJS) src/main_controller.cpp | deps $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(CORE_OBJS) src/main_controller.cpp -o $@ $(LDFLAGS) $(ACTIVATOR_LIBS)

$(VSOUNDCARD_BIN): $(CORE_OBJS) src/main_vsoundcard.cpp | deps $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(CORE_OBJS) src/main_vsoundcard.cpp -o $@ $(LDFLAGS) $(ACTIVATOR_LIBS)

$(TEST_BIN): $(CORE_OBJS) tests/test_main.cpp | deps $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(CORE_OBJS) tests/test_main.cpp -o $@ $(LDFLAGS) $(ACTIVATOR_LIBS)

test: $(TEST_BIN)
	./$(TEST_BIN)

run-controller: $(CONTROLLER_BIN)
	./$(CONTROLLER_BIN)

run-vsoundcard: $(VSOUNDCARD_BIN)
	./$(VSOUNDCARD_BIN)

clean:
	rm -rf $(BUILD_DIR)
