#
# Makefile
#
CC              = /usr/local/arm/5.4.0/usr/bin/arm-linux-gcc
LVGL_DIR_NAME   ?= lvgl
LVGL_DIR        ?= .

# 添加当前目录和设置页面目录到包含路径
CFLAGS          ?= -O3 -g0 -I$(LVGL_DIR)/ -I./freetype_tmp/include/freetype2 -I. -I./cjson -I./MQTT -I./sqlite3 -I./mbedtls/include -I./ffmpeg/include -I./alsa/include -DUSE_MBEDTLS -DSQLITE_THREADSAFE=0 -DSQLITE_OMIT_LOAD_EXTENSION -D__STDC_CONSTANT_MACROS

LDFLAGS         ?= -lm -L./freetype_tmp/lib -lfreetype -L./mbedtls/lib -Wl,--start-group -lmbedtls -lmbedx509 -lmbedcrypto -Wl,--end-group -lpthread -L./ffmpeg/lib -Wl,--start-group -lavcodec -lavformat -lavutil -lswscale -lswresample -Wl,--end-group -L./alsa/lib -lasound -ldl

BIN             = main
BUILD_DIR       = ./build
BUILD_OBJ_DIR   = $(BUILD_DIR)/obj
BUILD_BIN_DIR   = $(BUILD_DIR)/bin

prefix          ?= /usr
bindir          ?= $(prefix)/bin

#Collect the files to compile
MAINSRC          = ./main.c

CSRCS += $(shell find ./ui -type f -name '*.c')
# 添加cjson、config_manager和mqtt_manager源文件
CSRCS += ./cjson/cJSON.c
CSRCS += ./config_manager.c
CSRCS += ./mqtt_manager.c
CSRCS += ./sensor_data_manager.c
CSRCS += ./sqlite3/sqlite3.c
CSRCS += ./tb_rest_api.c
CSRCS += ./http_client.c

# 添加新创建的模块源文件
CSRCS += ./sync_time.c
CSRCS += ./device_manager.c
CSRCS += ./rpc_queue_manager.c
CSRCS += ./ui_queue_manager.c
CSRCS += ./device_registry.c
CSRCS += ./ai_tools.c
CSRCS += ./ai_agent.c
CSRCS += ./video_player.c
CSRCS += ./ble_controller.c

# 添加MQTT库源文件
CSRCS += ./MQTT/MQTTClient.c
CSRCS += ./MQTT/MQTTProtocolClient.c
CSRCS += ./MQTT/MQTTProtocolOut.c
CSRCS += ./MQTT/MQTTPacket.c
CSRCS += ./MQTT/MQTTPacketOut.c
CSRCS += ./MQTT/MQTTProperties.c
CSRCS += ./MQTT/MQTTReasonCodes.c
CSRCS += ./MQTT/Clients.c
CSRCS += ./MQTT/Tree.c
CSRCS += ./MQTT/LinkedList.c
CSRCS += ./MQTT/Socket.c
CSRCS += ./MQTT/SocketBuffer.c
CSRCS += ./MQTT/Thread.c
CSRCS += ./MQTT/Log.c
CSRCS += ./MQTT/MQTTTime.c
CSRCS += ./MQTT/utf-8.c
CSRCS += ./MQTT/Messages.c
CSRCS += ./MQTT/Base64.c
CSRCS += ./MQTT/SHA1.c
CSRCS += ./MQTT/Proxy.c
CSRCS += ./MQTT/WebSocket.c
CSRCS += ./MQTT/StackTrace.c
CSRCS += ./MQTT/Heap.c
CSRCS += ./MQTT/MQTTPersistence.c
CSRCS += ./MQTT/MQTTPersistenceDefault.c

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