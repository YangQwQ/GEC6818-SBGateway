#
# Makefile
#
CC              = /usr/local/arm/5.4.0/usr/bin/arm-linux-gcc
LVGL_DIR_NAME   ?= lvgl
LVGL_DIR        ?= ./lib
LVGL_PATH        = $(CURDIR)/lib/lvgl

# 添加当前目录和设置页面目录到包含路径
CFLAGS          ?= -O3 -g0 -I. -I./src -I./lib -I./lib/MQTT -I./prebuilt/freetype/include/freetype2 -I./prebuilt/mbedtls/include -I./prebuilt/ffmpeg/include -I./prebuilt/alsa/include -DUSE_MBEDTLS -DSQLITE_THREADSAFE=0 -DSQLITE_OMIT_LOAD_EXTENSION -D__STDC_CONSTANT_MACROS

LDFLAGS         ?= -lm -L./prebuilt/freetype/lib -lfreetype -L./prebuilt/mbedtls/lib -Wl,--start-group -lmbedtls -lmbedx509 -lmbedcrypto -Wl,--end-group -lpthread -L./prebuilt/ffmpeg/lib -lavcodec -lavformat -lavutil -lswscale -lswresample -L./prebuilt/alsa/lib -lasound -ldl -s

BIN             = main
BUILD_DIR       = ./build
BUILD_OBJ_DIR   = $(BUILD_DIR)/obj
BUILD_BIN_DIR   = $(BUILD_DIR)/bin

prefix          ?= /usr
bindir          ?= $(prefix)/bin

#Collect the files to compile
MAINSRC          = ./src/main.c

CSRCS += $(shell find ./ui -type f -name '*.c')
# 添加cjson、config_manager和mqtt_manager源文件
CSRCS += ./lib/cjson/cJSON.c
CSRCS += ./src/config_manager.c
CSRCS += ./src/mqtt_manager.c
CSRCS += ./src/sensor_data_manager.c
CSRCS += ./lib/sqlite3/sqlite3.c
CSRCS += ./src/tb_rest_api.c
CSRCS += ./src/http_client.c

# 添加新创建的模块源文件
CSRCS += ./src/sync_time.c
CSRCS += ./src/device_manager.c
CSRCS += ./src/rpc_queue_manager.c
CSRCS += ./src/ui_queue_manager.c
CSRCS += ./src/device_registry.c
CSRCS += ./src/ai_tools.c
CSRCS += ./src/ai_agent.c
CSRCS += ./src/video_player.c
CSRCS += ./src/ble_controller.c
CSRCS += ./src/uart_controller.c
CSRCS += ./src/task_scheduler.c
CSRCS += ./src/chat_table_parser.c

# 添加MQTT库源文件
CSRCS += ./lib/MQTT/MQTTClient.c
CSRCS += ./lib/MQTT/MQTTProtocolClient.c
CSRCS += ./lib/MQTT/MQTTProtocolOut.c
CSRCS += ./lib/MQTT/MQTTPacket.c
CSRCS += ./lib/MQTT/MQTTPacketOut.c
CSRCS += ./lib/MQTT/MQTTProperties.c
CSRCS += ./lib/MQTT/MQTTReasonCodes.c
CSRCS += ./lib/MQTT/Clients.c
CSRCS += ./lib/MQTT/Tree.c
CSRCS += ./lib/MQTT/LinkedList.c
CSRCS += ./lib/MQTT/Socket.c
CSRCS += ./lib/MQTT/SocketBuffer.c
CSRCS += ./lib/MQTT/Thread.c
CSRCS += ./lib/MQTT/Log.c
CSRCS += ./lib/MQTT/MQTTTime.c
CSRCS += ./lib/MQTT/utf-8.c
CSRCS += ./lib/MQTT/Messages.c
CSRCS += ./lib/MQTT/Base64.c
CSRCS += ./lib/MQTT/SHA1.c
CSRCS += ./lib/MQTT/Proxy.c
CSRCS += ./lib/MQTT/WebSocket.c
CSRCS += ./lib/MQTT/StackTrace.c
CSRCS += ./lib/MQTT/Heap.c
CSRCS += ./lib/MQTT/MQTTPersistence.c
CSRCS += ./lib/MQTT/MQTTPersistenceDefault.c

# 如果有其他自定义源文件，也可以在这里添加
# CSRCS += ./ui_shared.c     # 如果需要编译ui_shared.c的话

include $(LVGL_DIR)/lvgl/lvgl.mk

# CSRCS           +=$(LVGL_DIR)/mouse_cursor_icon.c 

OBJEXT          ?= .o

AOBJS           = $(ASRCS:.S=$(OBJEXT))
COBJS           = $(CSRCS:.c=$(OBJEXT))

MAINOBJ         = $(MAINSRC:.c=$(OBJEXT))

SRCS            = $(ASRCS) $(CSRCS) $(MAINSRC)
OBJS            = $(AOBJS) $(COBJS) $(MAINOBJ)
TARGET          = $(addprefix $(BUILD_OBJ_DIR)/, $(patsubst ./%, %, $(OBJS)))

## MAINOBJ -> OBJFILES


all: default

$(BUILD_OBJ_DIR)/%.o: %.c
	@mkdir -p $(dir $@)
	@$(CC)  $(CFLAGS) -c $< -o $@
	@echo "CC $<"

$(BUILD_OBJ_DIR)/%.o: %.S
	@mkdir -p $(dir $@)
	@$(CC)  $(CFLAGS) -c $< -o $@
	@echo "CC $<"


default: $(TARGET)
	@mkdir -p $(dir $(BUILD_BIN_DIR)/)
	$(CC) -o $(BUILD_BIN_DIR)/$(BIN) $(TARGET) $(LDFLAGS)

clean: 
	rm -rf $(BUILD_DIR)

install:
	install -d $(DESTDIR)$(bindir)
	install $(BUILD_BIN_DIR)/$(BIN) $(DESTDIR)$(bindir)

uninstall:
	$(RM) -r $(addprefix $(DESTDIR)$(bindir)/,$(BIN))

send: default
	ssh root@192.168.137.2 "killall -q main 2>/dev/null || true"
	scp -O ./build/bin/main   root@192.168.137.2:
cp:
	rm -f /mnt/e/Download/main
	cp ./build/bin/main /mnt/e/Download/
	chmod 777 /mnt/e/Download/main

run: send
	ssh root@192.168.137.2 "cd /root && nohup ./main > /dev/null 2>&1 &"