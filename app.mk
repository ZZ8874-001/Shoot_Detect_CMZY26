# CubeMX 重生成后，在 C_INCLUDES 后、CFLAGS/OBJECTS 前恢复此文件的 include。
APP_SOURCES = \
App/bsp/board.c \
App/bsp/board_boot.c \
App/bsp/power_monitor.c \
App/startup_config.c \
App/detect/startup_cal.c \
App/detect/highpass_cal.c \
App/detect/calibration_record.c \
App/detect/gate_profile.c \
App/detect/gate_package.c \
App/detect/gate_profile_store.c \
App/detect/gate_profile_default.c \
App/detect/gate_detector.c \
App/bsp/cal_store.c \
App/bsp/cal_flash.c \
App/bsp/driver_logic.c \
App/bsp/sample_clock.c \
App/bsp/adc_stream.c \
App/bsp/pulse_out.c \
App/bsp/analog_out.c \
App/bsp/emitter_pwm.c \
App/bsp/board_led.c \
App/comm/can_raw.c \
App/comm/cal_control.c \
App/comm/shot_report.c \
Common/shot_timing.c \
App/app/gate_app.c \
App/app/gate_marker.c \
App/app/main_app.c

C_SOURCES += $(APP_SOURCES)
C_INCLUDES += -IApp -IApp/bsp -IApp/comm -IApp/app -IApp/detect -ICommon

# 临时台架旁路已移除，旧命令必须明确失败。
ifneq ($(ANALOG_CHECK_BYPASS),)
$(error ANALOG_CHECK_BYPASS was removed; build without this option)
endif
