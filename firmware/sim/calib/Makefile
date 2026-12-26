# PC→P4 渲染耗时标定程序（见 calib_main.c）。用法：
#   make LVGL_DIR=<lvgl 9.4 源码> BUILD=<输出目录>      生成并运行 am_calib，约需 1 分钟
LVGL_DIR ?= ../lvgl
BUILD ?= build
CC = gcc
OPT ?= -O2

ifeq ($(OS),Windows_NT)
SHELL = cmd.exe
EXE := .exe
LIBS := -lgdi32 -luser32
MKDIR = if not exist "$(subst /,\,$(1))" mkdir "$(subst /,\,$(1))"
else
EXE :=
MKDIR = mkdir -p $(1)
endif

DEFS := -DLV_CONF_INCLUDE_SIMPLE -DLV_LVGL_H_INCLUDE_SIMPLE
CFLAGS := -std=gnu11 $(OPT) -w $(DEFS) -I. -I$(LVGL_DIR)
rwildcard = $(foreach d,$(wildcard $(1:=/*)),$(call rwildcard,$d,$2) $(filter $(subst *,%,$2),$d))
SRC := calib_main.c $(call rwildcard,$(LVGL_DIR)/src,*.c) \
       $(call rwildcard,$(LVGL_DIR)/demos/benchmark,*.c) $(call rwildcard,$(LVGL_DIR)/demos/widgets,*.c)

objname = $(BUILD)/obj/$(subst :,_,$(subst /,_,$(subst ../,,$(1:.c=.o))))
define compile_rule
$(call objname,$(1)): $(1) lv_conf.h | $(BUILD)/obj
	@$$(CC) $$(CFLAGS) -c $$< -o $$@
OBJS += $(call objname,$(1))
endef
$(foreach s,$(SRC),$(eval $(call compile_rule,$(s))))

BIN := $(BUILD)/am_calib$(EXE)

run: $(BIN)
	$(BIN)

$(BIN): $(OBJS)
	@$(CC) $(OPT) -o $@ $(BUILD)/obj/*.o -lm $(LIBS)

$(BUILD)/obj:
	@$(call MKDIR,$(BUILD)/obj)

.PHONY: run
