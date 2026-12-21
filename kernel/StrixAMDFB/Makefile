SDK_PATH   ?= $(shell xcrun --show-sdk-path)
KRNL_INC   := $(SDK_PATH)/System/Library/Frameworks/Kernel.framework/Versions/A/Headers
BUILD_DIR  ?= build

CXX        := clang++
KEXT_NAME  := StrixAMDFB
BUNDLE     := $(BUILD_DIR)/$(KEXT_NAME).kext
BIN        := $(BUNDLE)/Contents/MacOS/$(KEXT_NAME)

CXXFLAGS   := -target x86_64-apple-macos15.0 \
              -DKERNEL -DAPPLE -DNeXT \
              -mkernel \
              -nostdinc \
              -fno-builtin \
              -fno-common \
              -fno-exceptions \
              -fno-rtti \
              -fapple-kext \
              -mno-sse \
              -O2 \
              -Wall -Wextra -Wno-unused-parameter \
              -Wno-deprecated-declarations -Wno-inconsistent-missing-override \
              -I$(KRNL_INC) \
              -Iinclude

LDFLAGS    := -target x86_64-apple-macos15.0 \
              -Wl,-kext \
              -nostdlib \
              -Wl,-undefined,dynamic_lookup

OBJS       := $(BUILD_DIR)/StrixAMDFB.o $(BUILD_DIR)/StrixAMDFBExt.o $(BUILD_DIR)/kmod_glue.o

.PHONY: all clean

all: $(BIN)

$(BUILD_DIR)/%.o: src/%.cpp include/StrixAMDFB.hpp include/PhxAMDFB_Layout.h include/StrixHdrToneMap.h include/StrixPqMath109.h include/StrixPqPipe109.h include/StrixPipeColor.h include/StrixPipeColorTables.h include/strix_pipe_color_abi.h
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BIN): $(OBJS) Info.plist
	@mkdir -p $(BUNDLE)/Contents/MacOS
	$(CXX) $(LDFLAGS) $(OBJS) -o $(BIN)
	cp Info.plist $(BUNDLE)/Contents/Info.plist
	plutil -lint $(BUNDLE)/Contents/Info.plist
	codesign --force --sign - $(BUNDLE)

clean:
	@if [ -d "$(BUILD_DIR)" ]; then mv "$(BUILD_DIR)" "$(HOME)/.Trash/strixfb_build_$$(date +%s)"; fi
