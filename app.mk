# CubeMX 重生成后，在 C_INCLUDES 后、CFLAGS/OBJECTS 前恢复此文件的 include。
APP_SOURCES = \
App/bsp/board.c \
App/bsp/board_boot.c \
App/bsp/power_monitor.c \
App/startup_config.c \
App/detect/startup_cal.c \
App/bsp/driver_logic.c \
App/bsp/sample_clock.c \
App/bsp/adc_stream.c \
App/bsp/pulse_out.c \
App/bsp/analog_out.c \
App/bsp/emitter_pwm.c \
App/bsp/board_led.c \
App/comm/can_raw.c \
App/app/main_app.c

C_SOURCES += $(APP_SOURCES)
C_INCLUDES += -IApp -IApp/bsp -IApp/comm -IApp/app -IApp/detect

# 开关默认值仅在startup_config.h定义；显式构建覆盖必须使用独立BUILD_DIR。
ifneq ($(ANALOG_CHECK_BYPASS),)
C_DEFS += -DAPP_ANALOG_CHECK_BYPASS=$(ANALOG_CHECK_BYPASS)
endif
