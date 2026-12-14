VERSION := 0.3.0

CC  ?= gcc
CXX ?= g++
PKG_CONFIG ?= pkg-config
MOC ?= $(shell \
	d=$$($(PKG_CONFIG) --variable=libexecdir Qt6Core 2>/dev/null); \
	for p in "$$d/moc" /usr/lib/qt6/moc /usr/lib/qt6/libexec/moc /usr/libexec/qt6/moc $$(command -v moc-qt6 2>/dev/null) $$(command -v moc 2>/dev/null); do \
		[ -x "$$p" ] && { echo "$$p"; break; }; \
	done)

# Pure C11 hook layer flags: zero libstdc++, zero libm, zero libatomic, LTO + strip
LAYER_CFLAGS := -std=c11 -Os -flto=auto -fPIC -fvisibility=hidden \
                -ffunction-sections -fdata-sections -fno-asynchronous-unwind-tables \
                -Wall -Wextra -Wno-unused-parameter -DPACER_VERSION=\"$(VERSION)\"
LAYER_LDFLAGS := -shared -Wl,--gc-sections -Wl,--strip-all -Wl,--no-undefined -Wl,-z,nodelete -pthread -ldl

# Pure C11 CLI flags
CTL_CFLAGS  := -std=c11 -Os -flto=auto -ffunction-sections -fdata-sections -fno-asynchronous-unwind-tables \
               -Wall -Wextra -Wno-unused-parameter -DPACER_VERSION=\"$(VERSION)\"
CTL_LDFLAGS := -Wl,--gc-sections -Wl,--strip-all

# Native C++17 Qt6 Widgets GUI flags
QT_CFLAGS := $(shell $(PKG_CONFIG) --cflags Qt6Widgets Qt6Network zlib 2>/dev/null)
QT_LIBS   := $(shell $(PKG_CONFIG) --libs Qt6Widgets Qt6Network zlib 2>/dev/null) -ldl
MOC_INCS  := $(shell $(PKG_CONFIG) --cflags-only-I Qt6Widgets Qt6Network 2>/dev/null)

GUI_CXXFLAGS := -std=c++17 -Os -flto=auto -fPIC -ffunction-sections -fdata-sections \
                -Wall -Wextra -Wno-unused-parameter -DPACER_VERSION=\"$(VERSION)\" $(QT_CFLAGS)
GUI_LDFLAGS  := -Wl,--gc-sections -Wl,--strip-all $(QT_LIBS)

SRC  := layer/src
CORE := $(SRC)/core.c
HDRS := $(wildcard $(SRC)/*.h)

GUI_DIR := gui_cpp
GUI_MOC_HDRS := $(GUI_DIR)/updater.h $(GUI_DIR)/names.h $(GUI_DIR)/widgets.h $(GUI_DIR)/graph.h \
                $(GUI_DIR)/preset_page.h $(GUI_DIR)/settings_page.h $(GUI_DIR)/window.h
GUI_LIB_SRCS := $(GUI_DIR)/updater.cpp $(GUI_DIR)/config.cpp $(GUI_DIR)/live.cpp $(GUI_DIR)/names.cpp \
                $(GUI_DIR)/widgets.cpp $(GUI_DIR)/graph.cpp $(GUI_DIR)/preset_page.cpp \
                $(GUI_DIR)/settings_page.cpp $(GUI_DIR)/window.cpp
GUI_HDRS     := $(wildcard $(GUI_DIR)/*.h) $(SRC)/shm.h

GUI_LIB_OBJS := $(patsubst $(GUI_DIR)/%.cpp,build/gui_obj/%.o,$(GUI_LIB_SRCS))
GUI_MOC_SRCS := $(patsubst $(GUI_DIR)/%.h,build/moc/moc_%.cpp,$(GUI_MOC_HDRS))
GUI_MOC_OBJS := $(patsubst build/moc/%.cpp,build/gui_obj/%.o,$(GUI_MOC_SRCS))

all: build/x86_64/libVkLayer_pacer.so build/x86_64/libpacer_gl.so \
     build/i386/libVkLayer_pacer.so build/i386/libpacer_gl.so \
     build/pacer-ctl build/pacer build/tests/pacing_test

x86_64: build/x86_64/libVkLayer_pacer.so build/x86_64/libpacer_gl.so \
        build/pacer-ctl build/pacer build/tests/pacing_test

build/x86_64/libVkLayer_pacer.so: $(SRC)/vk_layer.c $(CORE) $(HDRS)
	@mkdir -p $(@D)
	$(CC) $(LAYER_CFLAGS) -m64 -o $@ $(SRC)/vk_layer.c $(CORE) $(LAYER_LDFLAGS)

build/x86_64/libpacer_gl.so: $(SRC)/gl_hook.c $(CORE) $(HDRS)
	@mkdir -p $(@D)
	$(CC) $(LAYER_CFLAGS) -m64 -o $@ $(SRC)/gl_hook.c $(CORE) $(LAYER_LDFLAGS)

build/i386/libVkLayer_pacer.so: $(SRC)/vk_layer.c $(CORE) $(HDRS)
	@mkdir -p $(@D)
	$(CC) $(LAYER_CFLAGS) -m32 -march=i686 -o $@ $(SRC)/vk_layer.c $(CORE) $(LAYER_LDFLAGS)

build/i386/libpacer_gl.so: $(SRC)/gl_hook.c $(CORE) $(HDRS)
	@mkdir -p $(@D)
	$(CC) $(LAYER_CFLAGS) -m32 -march=i686 -o $@ $(SRC)/gl_hook.c $(CORE) $(LAYER_LDFLAGS)

build/pacer-ctl: cli/pacer_ctl.c $(SRC)/shm.h
	@mkdir -p $(@D)
	$(CC) $(CTL_CFLAGS) -o $@ $< $(CTL_LDFLAGS)

build/moc/moc_%.cpp: $(GUI_DIR)/%.h
	$(if $(MOC),,$(error Qt6 moc not found))
	@mkdir -p $(@D)
	$(MOC) $(MOC_INCS) -DPACER_VERSION=\"$(VERSION)\" $< -o $@

build/gui_obj/%.o: $(GUI_DIR)/%.cpp $(GUI_HDRS)
	@mkdir -p $(@D)
	$(CXX) $(GUI_CXXFLAGS) -c -o $@ $<

build/gui_obj/moc_%.o: build/moc/moc_%.cpp $(GUI_HDRS)
	@mkdir -p $(@D)
	$(CXX) $(GUI_CXXFLAGS) -c -o $@ $<

build/pacer: $(GUI_DIR)/main.cpp $(GUI_LIB_OBJS) $(GUI_MOC_OBJS) $(GUI_HDRS)
	@mkdir -p $(@D)
	$(CXX) $(GUI_CXXFLAGS) -o $@ $(GUI_DIR)/main.cpp $(GUI_LIB_OBJS) $(GUI_MOC_OBJS) $(GUI_LDFLAGS)

build/tests/pacing_test: tests/pacing_test.c $(CORE) $(HDRS)
	@mkdir -p $(@D)
	$(CC) -std=c11 -O2 -I$(SRC) -Wall -Wextra -Wno-unused-parameter -o $@ tests/pacing_test.c $(CORE) -pthread -ldl -lm

build/tests/ctl_test: tests/ctl_test.c $(SRC)/shm.h
	@mkdir -p $(@D)
	$(CC) -std=c11 -O2 -I$(SRC) -Wall -Wextra -o $@ tests/ctl_test.c

build/tests/updater_test: tests/updater_test.cpp build/gui_obj/config.o build/gui_obj/updater.o build/gui_obj/moc_updater.o
	@mkdir -p $(@D)
	$(CXX) $(GUI_CXXFLAGS) -o $@ $^ $(GUI_LDFLAGS)

build/tests/gui_layout_test: tests/gui_layout_test.cpp $(GUI_LIB_OBJS) $(GUI_MOC_OBJS) $(GUI_HDRS)
	@mkdir -p $(@D)
	$(CXX) $(GUI_CXXFLAGS) -o $@ tests/gui_layout_test.cpp $(GUI_LIB_OBJS) $(GUI_MOC_OBJS) $(GUI_LDFLAGS)

clean:
	rm -rf build

test: build/tests/pacing_test build/pacer-ctl build/tests/ctl_test build/tests/gui_layout_test build/tests/updater_test
	build/tests/pacing_test 120 2
	build/tests/ctl_test
	build/tests/updater_test
	PACER_NO_DOWNLOAD=1 PACER_NO_UPDATE_CHECK=1 QT_QPA_PLATFORM=offscreen build/tests/gui_layout_test

install: all
	./install.sh

uninstall:
	./uninstall.sh

dist:
	@mkdir -p dist
	git archive --format=tar.gz --prefix=pacer-$(VERSION)/ -o dist/pacer-$(VERSION).tar.gz HEAD
	@echo dist/pacer-$(VERSION).tar.gz

build/tests/vk_smoke: tests/vk_smoke.cpp
	@mkdir -p $(@D)
	$(CXX) -O1 -g -std=c++17 -o $@ $< -lvulkan

build/dev-manifest/pacer.json: build/x86_64/libVkLayer_pacer.so
	@mkdir -p $(@D)
	./packaging/manifest.sh $(abspath build/x86_64/libVkLayer_pacer.so) VK_LAYER_PACER_limiter_dev > $@

build/tests/gl_smoke: tests/gl_smoke.c
	@mkdir -p $(@D)
	$(CC) -O1 -o $@ $< -lEGL -lGL

dev: all build/tests/vk_smoke build/tests/gl_smoke build/dev-manifest/pacer.json

.PHONY: all clean x86_64 test install uninstall dist dev
