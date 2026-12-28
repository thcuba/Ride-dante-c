CXX      ?= g++
CXXFLAGS ?= -std=c++20 -O2 -Wall -Wextra -Wpedantic -pthread -Iinclude
LDFLAGS  ?= -pthread

# Auto-detect official CLI Dante Activator (Linux x86_64) libraries:
# WITH_ACTIVATOR_MODULES=auto (default) | 1 | 0
WITH_ACTIVATOR_MODULES ?= auto

UNAME_S := $(shell uname -s)
ifeq ($(UNAME_S),Linux)
LDFLAGS += -ldl
endif

ifneq ($(WITH_ACTIVATOR_MODULES),0)
  # 1. OpenSSL
  ifneq ($(wildcard /usr/include/openssl/evp.h),)
    CXXFLAGS += -DDANTE_HAVE_OPENSSL
    LDFLAGS  += -lssl -lcrypto
  endif
  # 2. cURL
  ifneq ($(wildcard /usr/include/curl/curl.h)$(wildcard /usr/include/x86_64-linux-gnu/curl/curl.h),)
    CXXFLAGS += -DDANTE_HAVE_CURL
    LDFLAGS  += -lcurl
  endif
  # 3. jansson
  ifneq ($(wildcard /usr/include/jansson.h),)
    CXXFLAGS += -DDANTE_HAVE_JANSSON
    LDFLAGS  += -ljansson
  endif
  # 4. jsoncpp
  ifneq ($(wildcard /usr/include/jsoncpp/json/json.h),)
    CXXFLAGS += -DDANTE_HAVE_JSONCPP -I/usr/include/jsoncpp
    LDFLAGS  += -ljsoncpp
  else ifneq ($(wildcard /usr/include/json/json.h),)
    CXXFLAGS += -DDANTE_HAVE_JSONCPP
    LDFLAGS  += -ljsoncpp
  endif
  # 5. libsodium
  ifneq ($(wildcard /usr/include/sodium.h),)
    CXXFLAGS += -DDANTE_HAVE_LIBSODIUM
    LDFLAGS  += -lsodium
  endif
  # 6. zlib
  ifneq ($(wildcard /usr/include/zlib.h),)
    CXXFLAGS += -DDANTE_HAVE_ZLIB
    LDFLAGS  += -lz
  endif
  # 7. Boost
  ifneq ($(wildcard /usr/include/boost/version.hpp),)
    CXXFLAGS += -DDANTE_HAVE_BOOST
  endif
  # 8. standalone asio
  ifneq ($(wildcard /usr/include/asio.hpp),)
    CXXFLAGS += -DDANTE_HAVE_ASIO -DASIO_STANDALONE
  endif
  # 9. WebSocket++
  ifneq ($(wildcard /usr/include/websocketpp/version.hpp),)
    CXXFLAGS += -DDANTE_HAVE_WEBSOCKETPP
  endif
  # 10. mDNSResponder / Avahi DNS-SD compat
  ifneq ($(wildcard /usr/include/dns_sd.h),)
    CXXFLAGS += -DDANTE_HAVE_DNSSD
    LDFLAGS  += -ldns_sd
  endif
endif

BUILD_DIR := build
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

.PHONY: all test clean run-controller run-vsoundcard

all: $(CONTROLLER_BIN) $(VSOUNDCARD_BIN) $(TEST_BIN)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/%.o: src/%.cpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(CONTROLLER_BIN): $(CORE_OBJS) src/main_controller.cpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(CORE_OBJS) src/main_controller.cpp -o $@ $(LDFLAGS)

$(VSOUNDCARD_BIN): $(CORE_OBJS) src/main_vsoundcard.cpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(CORE_OBJS) src/main_vsoundcard.cpp -o $@ $(LDFLAGS)

$(TEST_BIN): $(CORE_OBJS) tests/test_main.cpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(CORE_OBJS) tests/test_main.cpp -o $@ $(LDFLAGS)

test: $(TEST_BIN)
	./$(TEST_BIN)

run-controller: $(CONTROLLER_BIN)
	./$(CONTROLLER_BIN)

run-vsoundcard: $(VSOUNDCARD_BIN)
	./$(VSOUNDCARD_BIN)

clean:
	rm -rf $(BUILD_DIR)
