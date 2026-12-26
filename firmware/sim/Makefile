# PC 模拟器（Windows + mingw-w64 gcc）。先取得 LVGL 源码：
#   git clone --depth 1 -b v9.4.0 https://github.com/lvgl/lvgl.git lvgl
# 然后：
#   make -j8            生成 build/am_sim.exe
#   make run            打开窗口
#   make shots          无窗口跑触摸脚本并截图到 build/shots
#   make VARIANT=bench BUILD=build-bench bench
#                       单线程版（无窗口），跑动画性能脚本；系数用 calib/ 的标定程序得到
LVGL_DIR ?= lvgl
BUILD ?= build
CC = gcc
OPT ?= -O2 -g

ifeq ($(OS),Windows_NT)
SHELL = cmd.exe
EXE := .exe
LIBS := -lgdi32 -luser32 -limm32
MKDIR = if not exist "$(subst /,\,$(1))" mkdir "$(subst /,\,$(1))"
else
EXE :=
LIBS :=
MKDIR = mkdir -p $(1)
endif

INC := -I. -I$(LVGL_DIR) -I../tests -I../components/fbswap/include \
       -I../components/am_core/include -I../components/sensirion/include \
       -I../components/am_ui/include -I../components/am_ui/src
DEFS := -DLV_CONF_INCLUDE_SIMPLE -DLV_LVGL_H_INCLUDE_SIMPLE
ifeq ($(VARIANT),bench)
DEFS += -DAM_SIM_BENCH
endif
CFLAGS_app := -std=gnu11 $(OPT) -Wall -Wextra $(DEFS) $(INC)
CFLAGS_third := -std=gnu11 $(OPT) -w $(DEFS) $(INC)

rwildcard = $(foreach d,$(wildcard $(1:=/*)),$(call rwildcard,$d,$2) $(filter $(subst *,%,$2),$d))

SRC_app := sim_main.c sim_backend.c sim_shot.c ../tests/fake_bus.c ../components/fbswap/fbswap.c \
           $(wildcard ../components/am_core/src/*.c) $(wildcard ../components/am_ui/src/*.c)
SRC_third := $(call rwildcard,$(LVGL_DIR)/src,*.c) \
             $(wildcard ../components/sensirion/src/*.c) $(wildcard ../components/am_ui/src/fonts/*.c)

ifeq ($(wildcard $(LVGL_DIR)/lvgl.h),)
$(error 找不到 $(LVGL_DIR)/lvgl.h，请先按本文件开头的说明取得 LVGL，或用 LVGL_DIR= 指定位置)
endif

# 每个源文件一个目标文件，路径里的分隔符换成下划线，全部平铺在 $(BUILD)/obj 下
objname = $(BUILD)/obj/$(subst :,_,$(subst /,_,$(subst ../,,$(1:.c=.o))))
define compile_rule
$(call objname,$(1)): $(1) lv_conf.h | $(BUILD)/obj
	@echo CC $$(notdir $$<)
	@$$(CC) $$(CFLAGS_$(2)) -MMD -MP -c $$< -o $$@
OBJS += $(call objname,$(1))
endef
$(foreach s,$(SRC_app),$(eval $(call compile_rule,$(s),app)))
$(foreach s,$(SRC_third),$(eval $(call compile_rule,$(s),third)))

BIN := $(BUILD)/am_sim$(EXE)

all: $(BIN)

$(BIN): $(OBJS)
	@echo LD $(notdir $@)
	@$(CC) $(OPT) -o $@ $(BUILD)/obj/*.o -lm $(LIBS)

$(BUILD)/obj:
	@$(call MKDIR,$(BUILD)/obj)

run: $(BIN)
	$(BIN)

shots: $(BIN)
	$(BIN) --shots $(BUILD)/shots

bench: $(BIN)
	$(BIN) --bench

-include $(wildcard $(BUILD)/obj/*.d)

.PHONY: all run shots bench
.DEFAULT_GOAL := all
