# rime-aime — librime/Squirrel dynamic plugin
# Builds build/librime-aime.dylib against the Squirrel installation.

SQUIRREL_APP ?= /Library/Input Methods/Squirrel.app
RIME_SRC     ?= .deps/librime
BOOST_INCLUDE ?= .deps/boost
BUILD        ?= build

RIME_LIB     := $(SQUIRREL_APP)/Contents/Frameworks/librime.1.dylib
TARGET       := $(BUILD)/librime-aime.dylib
TEST_BIN     := $(BUILD)/ai_candidate_test
MEMORY_TEST  := $(BUILD)/memory_test
TEST_RUNTIME := $(BUILD)/test-runtime

CXX       := clang++
CXXFLAGS  ?= -O2 -g -std=c++17 -Wall -Wextra -Wno-unused-parameter
ALL_CPPFLAGS := -I$(BUILD)/include -I$(RIME_SRC)/src -I$(BOOST_INCLUDE)
PLUGIN_SRC := src/ai_candidate_plugin.cc src/config.cc src/http.cc src/json.cc src/memory.cc src/squirrel_refresh.mm

.PHONY: all plugin test-runtime clean deps

all: plugin

plugin: $(TARGET)

$(BUILD)/include/rime/build_config.h:
	@mkdir -p $(BUILD)/include/rime
	@printf '%s\n' '#ifndef RIME_BUILD_CONFIG_H_' '#define RIME_BUILD_CONFIG_H_' '#define RIME_PLUGINS_DIR "rime-plugins"' '#endif' > $@

$(TARGET): $(PLUGIN_SRC) $(BUILD)/include/rime/build_config.h
	@mkdir -p $(BUILD)
	@test -f "$(RIME_LIB)" || { echo "librime not found at $(RIME_LIB)"; exit 1; }
	@test -f "$(RIME_SRC)/src/rime/translator.h" || { echo "librime headers not found at $(RIME_SRC); run scripts/setup_deps.sh"; exit 1; }
	@test -d "$(BOOST_INCLUDE)/boost" || { echo "Boost headers not found at $(BOOST_INCLUDE); run scripts/setup_deps.sh"; exit 1; }
	$(CXX) $(CXXFLAGS) -fPIC -fobjc-arc $(ALL_CPPFLAGS) -dynamiclib \
		-install_name @rpath/librime-aime.dylib \
		-o $@ $(PLUGIN_SRC) "$(RIME_LIB)" -lcurl -lc++ \
		-framework AppKit -framework Foundation \
		-Wl,-no_warn_duplicate_libraries

# Copies Squirrel's librime plus our plugin into a self-contained runtime dir
# so the headless test harness loads the plugin exactly like Squirrel does.
test-runtime: $(TARGET)
	@mkdir -p $(TEST_RUNTIME)/rime-plugins
	@cp "$(RIME_LIB)" $(TEST_RUNTIME)/librime.1.dylib
	@rm -f $(TEST_RUNTIME)/rime-plugins/*.dylib
	@cp $(TARGET) $(TEST_RUNTIME)/rime-plugins/librime-aime.dylib

$(TEST_BIN): tests/ai_candidate_test.cc test-runtime
	$(CXX) -O2 -g -std=c++17 -Wall -Wextra -Wno-unused-parameter \
		-I$(RIME_SRC)/src -o $@ tests/ai_candidate_test.cc \
		$(TEST_RUNTIME)/librime.1.dylib -framework CoreFoundation -lc++ \
		-Wl,-rpath,@loader_path/test-runtime -Wl,-no_warn_duplicate_libraries

tests: $(TEST_BIN) $(MEMORY_TEST)

$(MEMORY_TEST): tests/memory_test.cc src/memory.cc src/json.cc
	$(CXX) -O2 -g -std=c++17 -Wall -Wextra -Isrc -o $@ tests/memory_test.cc src/memory.cc src/json.cc -lc++ \
		-Wl,-no_warn_duplicate_libraries

clean:
	rm -rf $(BUILD)/librime-aime.dylib $(BUILD)/ai_candidate_test \
		$(BUILD)/test-runtime $(BUILD)/test-user
