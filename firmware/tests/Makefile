# 主机单元测试（mingw-w64 / Linux / macOS 的 gcc 均可）
#   make        构建并运行
BUILD ?= build
CC = gcc
CFLAGS ?= -std=c99 -O1 -g -Wall -Wextra
INC := -I../components/am_core/include -I../components/sensirion/include -I../components/fbswap/include -I.
SRC := test_main.c test_fbswap.c fake_bus.c ../components/fbswap/fbswap.c \
       $(wildcard ../components/am_core/src/*.c) \
       $(wildcard ../components/sensirion/src/*.c)

ifeq ($(OS),Windows_NT)
EXE := .exe
MKDIR = if not exist "$(subst /,\,$(1))" mkdir "$(subst /,\,$(1))"
else
EXE :=
MKDIR = mkdir -p $(1)
endif

BIN := $(BUILD)/test_am$(EXE)

run: $(BIN)
	@$(call MKDIR,$(BUILD)/tmp)
	$(BIN) $(BUILD)/tmp

$(BIN): $(SRC) fake_bus.h ../components/fbswap/include/fbswap.h
	@$(call MKDIR,$(BUILD))
	$(CC) $(CFLAGS) $(INC) $(SRC) -lm -o $@

.PHONY: run
