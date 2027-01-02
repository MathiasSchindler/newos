ROOT := ../..
BUILD := build
WASM_CC ?= $(shell if [ -x /opt/homebrew/opt/llvm/bin/clang ]; then echo /opt/homebrew/opt/llvm/bin/clang; else echo clang; fi)
NCC ?= $(ROOT)/build/$(if $(filter Darwin,$(shell uname -s)),macos-aarch64,freestanding-linux-$(shell uname -m))/ncc
MANIFEST := $(ROOT)/src/compiler/source_manifest.h
COMPILER := $(shell sed -n '/^.*define FOREACH_COMPILER_SOURCE(X)/,/^$$/p' $(MANIFEST) | cut -d '"' -f2 -s)
COMPILER := $(filter-out src/compiler/driver.c src/compiler/linker%,$(COMPILER))
RUNTIME := src/shared/runtime/memory.c src/shared/runtime/string.c src/shared/runtime/parse.c \
	src/shared/runtime/io.c src/shared/tool_file.c src/shared/tool_io.c src/shared/tool_path.c \
	src/shared/tool_binary.c
SOURCES := ncc_wasm.c platform_wasm.c $(addprefix $(ROOT)/,$(COMPILER) $(RUNTIME))
HEADERS := $(wildcard $(ROOT)/src/compiler/*.h $(ROOT)/src/compiler/targets/*.h \
	$(ROOT)/src/shared/*.h $(ROOT)/src/platform/common/*.h $(ROOT)/src/arch/features.h \
	$(ROOT)/src/arch/aarch64/ncc/*.h)
WASM_FLAGS := --target=wasm32-unknown-unknown -std=c23 -Oz -flto -ffreestanding -fno-builtin \
	-Wall -Wextra -fno-stack-protector -ffunction-sections -fdata-sections \
	-DRT_LARGE_CACHE_MAX_BYTES=0 -I$(ROOT)/src/shared -I$(ROOT)/src/compiler \
	-nostdlib -Wl,--no-entry,--export-memory,--gc-sections,--stack-first \
	-Wl,-z,stack-size=8388608,--max-memory=67108864

.PHONY: all test serve
all: $(BUILD)/ncc.wasm $(addprefix $(BUILD)/,index.html style.css app.js worker.js compiler.mjs object.mjs diff.mjs syntax.js)

$(BUILD):
	mkdir -p $@

$(BUILD)/ncc.wasm: $(SOURCES) $(HEADERS) Makefile | $(BUILD)
	$(WASM_CC) $(WASM_FLAGS) $(SOURCES) -o $@

$(BUILD)/syntax.js: ../git/wasm/syntax.js | $(BUILD)
	cp $< $@

$(BUILD)/%: % | $(BUILD)
	cp $< $@

test: all
	node test.mjs "$(abspath $(NCC))"

serve: all
	python3 -m http.server 8080 --bind 127.0.0.1 --directory $(BUILD)
