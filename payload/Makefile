# PS5 Suite Server - Makefile
# Uses the maintained ps5-payload-dev/sdk (2026 release, v0.43+)

PS5_PAYLOAD_SDK ?= /opt/ps5-payload-sdk
PS5_IP          ?= 192.168.0.160

CC  := $(PS5_PAYLOAD_SDK)/bin/prospero-clang
CXX := $(PS5_PAYLOAD_SDK)/bin/prospero-clang++
LD  := $(PS5_PAYLOAD_SDK)/bin/prospero-lld
DEPLOY := $(PS5_PAYLOAD_SDK)/bin/prospero-deploy

ELF := ps5_suite_server.elf
CFLAGS := -Wall -Wno-deprecated-non-prototype -O3

all: $(ELF)

# Static link like the proven game_mounter/working-v6 model — libkernel_sys
# (NOT kernel_web: externs like sceKernelGetCpuTemperature don't exist in the
# runtime web variant and would make the ELF fail to launch).
$(ELF): main.c suite_link.c sl_secure.c trophy_date.h trophy_ps4.h vpad.h remoteplay.h webui_data.h pkg_ipc.h pkg_helper_data.h
	$(CC) $(CFLAGS) -Wl,--wrap=kernel_copyin,--wrap=kernel_copyout -o $@ $< -lkernel_sys -lSceSystemService -lSceUserService -lSceAppInstUtil -lSceNetCtl -lScePad -lSceFsInternalForVsh -lsqlite3
	$(PS5_PAYLOAD_SDK)/bin/llvm-strip $@

# The package installer runs as a process of its own (see pkg_helper.c); the
# server carries it inside and loads it when it is first needed. The installer
# library only loads after the system and user service ones, so the helper asks
# for them in the server's order.
pkg_helper.elf: pkg_helper.c pkg_ipc.h
	$(CC) $(CFLAGS) -Wl,--no-as-needed -o $@ $< -lkernel_sys -lSceSystemService -lSceUserService -lSceAppInstUtil
	$(PS5_PAYLOAD_SDK)/bin/llvm-strip $@

pkg_helper_data.h: pkg_helper.elf
	{ echo 'static const unsigned char g_pkg_helper_elf[] = {'; \
	  xxd -i < $<; \
	  echo '};'; \
	  echo 'static const unsigned int g_pkg_helper_elf_len = sizeof(g_pkg_helper_elf);'; } > $@

# The web UI page is edited as plain HTML and embedded as a byte array.
webui_data.h: webui/index.html
	{ echo 'static const unsigned char g_webui_html[] = {'; \
	  xxd -i < $<; \
	  echo '};'; \
	  echo 'static const unsigned int g_webui_html_len = sizeof(g_webui_html);'; } > $@

# Push the freshly built payload straight to the console (elfldr must be
# running; uses the http:// URI support added in SDK v0.36.1).
deploy: $(ELF)
	$(DEPLOY) http://$(PS5_IP):9021 $(ELF)

clean:
	rm -f $(ELF) pkg_helper.elf pkg_helper_data.h

.PHONY: all clean deploy
