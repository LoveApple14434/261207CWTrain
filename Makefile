#=============================================================================
#  CH552G 工程 - Makefile
#  使用 Keil C51 命令行工具链 (C51 / A51 / BL51 / OH51)
#
#  用法:
#     make            # 编译并生成 build/ch552_test.hex
#     make clean      # 清理 build 目录
#     make size       # 显示代码/数据区占用情况
#
#  若 Keil 安装在其他位置, 可在命令行覆盖:
#     make C51_DIR="D:/Keil_v5/C51"
#=============================================================================

# ------------------------------ 工具链 --------------------------------------
C51_DIR   ?= D:/Program/Keil_v5/C51
C51       := "$(C51_DIR)/BIN/C51.exe"
A51       := "$(C51_DIR)/BIN/A51.EXE"
BL51      := "$(C51_DIR)/BIN/BL51.EXE"
OH51      := "$(C51_DIR)/BIN/OH51.EXE"

# BL51 通过 C51LIB 环境变量查找 C51S.LIB 等库文件
export C51LIB := $(C51_DIR)/LIB

# 标准启动代码 (需要初始化 SP / 清零变量区). 如需自定义, 可拷到 src/ 后覆盖:
#     make STARTUP=src/STARTUP.A51
STARTUP   ?= $(C51_DIR)/LIB/STARTUP.A51

# ------------------------------ 工程配置 ------------------------------------
TARGET    ?= ch552_test
BUILD     := build
SRC       := src

C_SRCS    := $(wildcard $(SRC)/*.c)
C_OBJS    := $(patsubst $(SRC)/%.c,$(BUILD)/%.obj,$(C_SRCS))
OBJS      := $(BUILD)/STARTUP.obj $(C_OBJS)

# ------------------------------ 编译选项 ------------------------------------
# SMALL           : 小内存模式, 变量全部放内部 RAM (CH552 有 256B)
# OPTIMIZE(8,SPEED): 最高优化等级, 偏向速度
# INCDIR          : 头文件搜索路径 (CH552.H 在工程根目录)
# DEBUG/BROWSE    : 生成调试信息, 便于 uVision / 仿真器使用
# 注意: 含括号的参数必须整体加引号, 否则会被 shell 解释成子 shell
#       INCDIR 只允许出现一次, 多个路径用 ';' 分隔
CFLAGS    := SMALL "OPTIMIZE(8,SPEED)" "INCDIR(.;$(SRC))" DEBUG BROWSE

# BL51 输入文件需要用逗号分隔
empty     :=
space     := $(empty) $(empty)
comma     := ,
OBJ_LIST  := $(subst $(space),$(comma),$(OBJS))

# ------------------------------ 目标 ----------------------------------------
.PHONY: all clean size

all: $(BUILD)/$(TARGET).hex

# 编译 C 源文件
$(BUILD)/%.obj: $(SRC)/%.c | $(BUILD)
	$(C51) "$<" $(CFLAGS) "OBJECT($@)" "PRINT($(BUILD)/$*.lst)"

# 汇编启动代码
$(BUILD)/STARTUP.obj: $(STARTUP) | $(BUILD)
	$(A51) "$<" "OBJECT($@)" "PRINT($(BUILD)/STARTUP.lst)"

# 链接 (生成绝对目标文件, 无扩展名)
$(BUILD)/$(TARGET): $(OBJS)
	$(BL51) $(OBJ_LIST) TO $@

# 转换为 Intel HEX
$(BUILD)/$(TARGET).hex: $(BUILD)/$(TARGET)
	$(OH51) "$<"

$(BUILD):
	@mkdir -p $(BUILD)

# 代码/数据区占用 (信息来自链接器生成的 .m51 映射文件)
size: $(BUILD)/$(TARGET)
	@echo "--- code/data size ---"
	@grep -i "Program Size" $(BUILD)/$(TARGET).m51
	@echo "--- internal RAM layout ---"
	@grep -E "(REG BANK|DATA|IDATA)" $(BUILD)/$(TARGET).m51

clean:
	rm -rf $(BUILD)
