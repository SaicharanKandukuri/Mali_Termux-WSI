# Android API
TARGET  ?= aarch64-linux-android29

ifeq ($(origin CC),default)
CC := clang
endif
ifeq ($(origin CXX),default)
CXX := clang++
endif
CFLAGS   ?= -O2 -Wall -fPIC
CFLAGS   += --target=$(TARGET)
CXXFLAGS ?= -O2 -Wall -fPIC
CXXFLAGS += --target=$(TARGET)
BUILD    := build
BIN      := bin
LDFLAGS  += --target=$(TARGET) -L$(BUILD)
MALI_CL_LIB ?= /vendor/lib64/egl/libGLES_mali.so
NM          ?= nm
BIN      ?= $PREFIX/bin

# ---- Vulkan ----
VK_DIR  := API/Vulkan
VK_SRC  := $(VK_DIR)/Scripts/libvulkan.c
VK_DEPS := $(wildcard $(VK_DIR)/Include/*)
VK_OUT  := $(BUILD)/libvulkan.so.1
VK_WL_SRC := $(BUILD)/wayland/linux-dmabuf-protocol.c
VK_WL_HDR := $(BUILD)/wayland/linux-dmabuf-client.h
VK_CFLAGS := -I$(BUILD)/wayland
VK_LIBS := -lxcb -lxcb-dri3 -lxcb-present -ldl -lpthread -lxcb-shm -lwayland-client

# BCn texture emulation (compute shaders): C++ part linked into libvulkan.so
VK_BC_SRC    := $(VK_DIR)/Scripts/vkdt_impl.cpp
VK_BC_OBJ    := $(BUILD)/vk/vkdt_impl.o
VK_BC_HDRS   := $(VK_DIR)/Include/vk_astc_glsl.h $(VK_DIR)/Include/vk_desktop_texture.h $(VK_DIR)/Include/vk_desktop_texture_c.h
VK_BC_DIR    ?= $(abspath $(VK_DIR)/bc_shaders)
VK_BC_DEFS   := -DVKDT_DEFAULT_SHADER_DIR='"$(VK_BC_DIR)"'
VK_CXXFLAGS  := -std=c++17 -fvisibility=hidden -fno-exceptions -fno-rtti -I$(VK_DIR)/Include -Wno-unused-function
GLSLC        ?= glslc
VK_BC_NAMES  := bc1 bc2 bc3 bc4 bc5 bc7 bc6h_uf16 bc6h_sf16
VK_BC_GLSL   := $(BUILD)/bc_glsl
VK_BC_SPV    := $(foreach n,$(VK_BC_NAMES),$(VK_BC_DIR)/$(n)_dec.spv $(VK_BC_DIR)/$(n)_enc.spv $(VK_BC_DIR)/$(n)_astc.spv)

ifeq ($(XLIB),1)
VK_FLAGS += -DWSI_XLIB
VK_LIBS  += -lX11 -lX11-xcb
endif

ifeq ($(GLIBC),1)
VK_FLAGS += -DSHIM_GLIBC
endif

# ---- GLU ----
GLU_DIR    := API/GL/GLU
TESS_DIR   := src/libtess2
GLU_SRC    := $(wildcard $(GLU_DIR)/Scripts/*.c)
TESS_SRC   := $(wildcard $(TESS_DIR)/Source/*.c)
GLU_OBJ    := $(patsubst %.c,$(BUILD)/glu/%.o,$(GLU_SRC) $(TESS_SRC))
GLU_OUT    := $(BUILD)/libGLU.so.1
GLU_CFLAGS := -I$(TESS_DIR)/Include -I$(TESS_DIR)/Source

# ---- GLUT ----
GLUT_DIR    := API/GL/GLUT
GLUT_SRC    := $(wildcard $(GLUT_DIR)/Scripts/*.c)
GLUT_OBJ    := $(patsubst %.c,$(BUILD)/glut/%.o,$(GLUT_SRC))
GLUT_OUT    := $(BUILD)/libglut.so.3
GLUT_CFLAGS := -I$(GLUT_DIR)/Include

# ---- GLFW ----
GLFW_DIR    := API/GL/GLFW
GLFW_SRC    := $(wildcard $(GLFW_DIR)/Scripts/*.c)
GLFW_OUT    := $(BUILD)/libglfw.so.3
GLFW_CFLAGS := -Isrc/glfw/include
GLFW_LIBS   := -lxcb -lxcb-randr -lxcb-xkb -lxkbcommon -lxkbcommon-x11 -lEGL -ldl -lm -lpthread

# ---- GBM ----
GBM_DIR  := API/EGL/GBM
GBM_SRC  := $(wildcard $(GBM_DIR)/Scripts/*.c)
GBM_OUT  := $(BUILD)/libgbm.so.1
GBM_DEFS :=

# ---- DRM ----
PREFIX     ?= /data/data/com.termux/files/usr
DRM_DIR    := API/drm
DRM_SRC    := $(wildcard $(DRM_DIR)/Scripts/*.c)
DRM_OUT    := $(BUILD)/libdrm.so.2
DRM_SINK_OUT := $(BUILD)/libdrm_ahb_log.so
DRM_CFLAGS := -D_GNU_SOURCE -I$(PREFIX)/include -I$(PREFIX)/include/libdrm -lnativedisplay -lnativewindow

# ---- DRI (VA-API) ----
DRI_DIR    := API/dri
DRI_SRC    := $(wildcard $(DRI_DIR)/Scripts/*.c)
DRI_DEPS   := $(wildcard $(DRI_DIR)/Include/*)
DRI_OUT    := $(BUILD)/ahb_drv_video.so
DRI_CFLAGS := -D_GNU_SOURCE -I$(DRI_DIR)/Include -I$(PREFIX)/include

# ---- GLES ----
GLES_DIR      := API/GLES
GLES_SRC      := $(GLES_DIR)/Scripts/libGLESv2_shim.c
GLES_CM_SRC   := $(GLES_SRC)
GLES_EXT_OBJ  := $(BUILD)/gl_ext/gl_texture_view.o $(BUILD)/gl_ext/zf_impl.o
GLES_DEPS     := $(wildcard $(GLES_DIR)/Include/*) $(wildcard API/EGL/Include/*) \
                 API/GL/Extensions/Include/gl_texture_view.h API/GL/Extensions/Include/shim_texture_view.inc API/GL/Extensions/Scripts/zf_glue.inc
GLES_OUT      := $(BUILD)/libGLESv2.so.2
GLES_CM_OUT   := $(BUILD)/libGLESv1_CM.so.1
GLES_CFLAGS   := -I$(GLES_DIR)/Include -IAPI/EGL/Include -IAPI/Vulkan/Include -IAPI/GL/Extensions/Include -IAPI/GL/Extensions/Scripts
GLES_CM_CFLAGS:= $(GLES_CFLAGS) -DGLES_CM_SHIM
GLES_LIBS     := -lxcb -lxcb-dri3 -lxcb-present -ldl -lpthread

# BCn -> ASTC 4x4 transcoding (compute shaders), C++ part linked into libGLESv2.so / libGLESv1_CM.so
GLES_BCN_SRC      := $(GLES_DIR)/Scripts/shim_bcn.cpp
GLES_BCN_OBJ      := $(BUILD)/gles/shim_bcn.o
GLES_BCN_HDRS     := $(GLES_DIR)/Include/shim_bcn.h \
                     API/GL/Extensions/Include/gl_desktop_texture.h \
                     API/GL/Extensions/Include/gl_desktop_astc.h
# No libc++/libc++abi at load time: std::string/vector are instantiated in this object (EXTERN_TEMPLATE off),
# no exceptions/RTTI/guard variables, allocation + abort hooks are defined in shim_bcn.cpp.
GLES_BCN_CXXFLAGS := -std=c++17 -fvisibility=hidden -fno-exceptions -fno-rtti -fno-threadsafe-statics \
                     -D_LIBCPP_DISABLE_EXTERN_TEMPLATE \
                     -I$(GLES_DIR)/Include -IAPI/GL/Extensions/Include -I$(PREFIX)/include \
                     -Wno-unused-function -Wno-unused-variable
# imported symbols that must NOT remain in the GLES libraries (bionic's __cxa_atexit/__cxa_finalize are fine)
GLES_RT_PATTERN   := ' (bcn_|_ZNSt|_ZNKSt|_ZSt|_Znw|_Zna|_Zdl|__cxa_|__gxx_|_Unwind_)'

# ---- EGL ----
EGL_DIR    := API/EGL
WL_GEN     := $(BUILD)/wayland
SCANNER    ?= wayland-scanner
WP := $(PREFIX)/share/wayland-protocols

WL_CLIENT_PROTOS := \
  linux-dmabuf=$(WP)/unstable/linux-dmabuf/linux-dmabuf-unstable-v1.xml

WL_CLIENT_NAMES := $(foreach p,$(WL_CLIENT_PROTOS),$(word 1,$(subst =, ,$(p))))

EGL_GEN_C := $(foreach n,$(WL_CLIENT_NAMES),$(WL_GEN)/$(n)-protocol.c) \
             $(WL_GEN)/wayland-drm-protocol.c
EGL_GEN_H := $(foreach n,$(WL_CLIENT_NAMES),$(WL_GEN)/$(n)-client.h) \
             $(WL_GEN)/wayland-drm-server-protocol.h
DRM_XML    ?= src/mesa/src/egl/wayland/wayland-drm/wayland-drm.xml
EGL_SRC    := $(EGL_DIR)/Scripts/egl_x11_shim.c \
              $(EGL_DIR)/Scripts/wsi_wayland.c \
              $(EGL_DIR)/Scripts/wl_server.c \
              $(EGL_DIR)/Scripts/shim_egl3d.c
EGL_OBJ    := $(patsubst $(EGL_DIR)/Scripts/%.c,$(BUILD)/egl/%.o,$(EGL_SRC)) \
              $(patsubst $(WL_GEN)/%.c,$(BUILD)/egl/%.o,$(EGL_GEN_C))
EGL_DEPS   := $(wildcard $(EGL_DIR)/Include/*) $(wildcard $(EGL_DIR)/Extensions/Include/*)
EGL_OUT    := $(BUILD)/libEGL.so.1
EGL_CFLAGS := -I$(EGL_DIR)/Include -I$(WL_GEN) -I$(PREFIX)/include -IAPI/Vulkan/Include -IAPI/EGL/Extensions/Include
EGL_LIBS   := -lxcb -lxcb-dri3 -lxcb-present -lxcb-xfixes -lwayland-client -lwayland-server -ldl -lpthread

# ---- SPIRV-Cross (GL_ARB_gl_spirv) ----
SPV_LIBS ?= -Wl,--start-group \
            -lspirv-cross-c -lspirv-cross-glsl -lspirv-cross-hlsl -lspirv-cross-msl \
            -lspirv-cross-cpp -lspirv-cross-reflect -lspirv-cross-core \
            -lglslang -lglslang-default-resource-limits -lSPIRV \
            -Wl,--whole-archive -lSPIRV-Tools-opt -lSPIRV-Tools -Wl,--no-whole-archive \
            -Wl,--end-group -Wl,--exclude-libs,ALL

# ---- GL ----
GL_DIR        := API/GL
GL_EXT_DIR    := $(GL_DIR)/Extensions
GL_EXT_INC    := -I$(GL_EXT_DIR)/Include
GL_EXT_SRC    := $(wildcard $(GL_EXT_DIR)/Scripts/*.c)
GL_EXT_OBJ    := $(patsubst $(GL_EXT_DIR)/Scripts/%.c,$(BUILD)/gl_ext/%.o,$(GL_EXT_SRC))

GL_SRC        := $(GL_DIR)/Scripts/glx_shim.c
GL_SHIM_OBJ   := $(BUILD)/gl/glx_shim.o
GL_BRIDGE_SRC := $(GL_EXT_DIR)/Scripts/gl_dt_bridge.cpp
GL_BRIDGE_OBJ := $(BUILD)/gl/gl_dt_bridge.o
GL_GLSLANG_SRC := $(GL_DIR)/Scripts/gl_glslang.cpp
GL_GLSLANG_OBJ := $(BUILD)/gl/gl_glslang.o
GL_OUT        := $(BUILD)/libGL.so.1
GL_DEPS       := $(wildcard $(GL_DIR)/Scripts/*) $(wildcard $(GL_DIR)/Include/*) \
                 $(wildcard $(GL_EXT_DIR)/Include/*) $(wildcard $(GL_EXT_DIR)/Scripts/*) \
                 $(GLES_DIR)/Scripts/libGLESv2_shim.c $(GLES_DEPS) src/bcdec/bcdec.h
GL_CFLAGS     := -I$(GL_DIR)/Include -I$(GL_DIR)/Scripts $(GL_EXT_INC) \
                 -I$(GLES_DIR)/Scripts -I$(GLES_DIR)/Include -IAPI/EGL/Include \
                 -IAPI/Vulkan/Include -Isrc/bcdec -I$(PREFIX)/include \
                 -Wno-unused-function -Wno-misleading-indentation -DGLX_SHIM_BUILD
GL_CXXFLAGS   := -std=c++17 -fvisibility=hidden -I$(GL_DIR)/Include $(GL_EXT_INC) -I$(PREFIX)/include \
                 -Wno-unused-function -Wno-unused-variable
GL_LIBS       := -lxcb -lxcb-shm -lxcb-dri3 -lxcb-damage -lxcb-xfixes -lxcb-present -lEGL $(SPV_LIBS) -ldl -lpthread -lm -lc++

# ---- OpenVG ----
VG_DIR      := API/VG
VG_TOOLS_DIR:= $(VG_DIR)/Tools
VG_SRC      := $(wildcard $(VG_DIR)/Scripts/*.c)
VG_OBJ      := $(patsubst %.c,$(BUILD)/vg/%.o,$(VG_SRC) $(TESS_SRC))
VG_OUT      := $(BUILD)/libOpenVG.so.1
VG_CFLAGS   := -I$(VG_DIR)/include -I$(TESS_DIR)/Include -I$(TESS_DIR)/Source \
               -fvisibility=hidden -Wno-unused-function
VG_LIBS     := -lGLESv2 -lEGL -lm
VG_VERSION_STR ?= 0.3.0
VG_CFLAGS   += -DSHVG_VERSION='"$(VG_VERSION_STR)"'
VG_INFO     := $(BIN)/vginfo
VG_INFO_SRC := $(VG_TOOLS_DIR)/vginfo.c
VG_TEST     := $(BIN)/vgtest
VG_TEST_SRC := $(VG_TOOLS_DIR)/vgtest.c

# ---- OpenCL ----
CL_DIR      := API/CL
CL_SRC      := $(CL_DIR)/Scripts/libOpenCL_shim.c
CL_OUT      := $(BUILD)/libOpenCL.so.1
CL_MAP      := $(BUILD)/cl/cl.map
CL_LIST_H   := $(BUILD)/cl/cl_list.h
CL_GEN_SH   := $(BUILD)/cl/gen_cl_exports.sh
CL_CFLAGS   := -I$(CL_DIR)/Include -I$(BUILD)/cl -IAPI/EGL/Include
CL_LIBS     := -ldl

# ---- DirectX (D3D10 over GLES) ----
D3D_DIR      := API/DirectX
D3D_SRC      := $(D3D_DIR)/Scripts/d3dc_so.cpp
MALI_GL_LIB  ?= /vendor/lib64/egl/libGLES_mali.so
D3D_GEN_H    := $(D3D_DIR)/Include/d3dc_gl_calls.h
D3D_DEPS     := $(wildcard $(D3D_DIR)/Include/*) $(D3D_DIR)/Scripts/dxgi_so.inc $(wildcard $(GL_DIR)/Include/*) $(wildcard $(GL_EXT_DIR)/Include/*) API/EGL/Include/mali_sphal.h $(D3D_GEN_H)
D3D_OUT      := $(BUILD)/libd3dc10.so
D3D_TEST_SRC := $(D3D_DIR)/Tools/d3dtest.cpp
D3D_TEST     := $(BIN)/d3dtest
D3D_CXXFLAGS := -std=c++17 -fvisibility=hidden -I$(D3D_DIR)/Include -I$(GL_DIR)/Include $(GL_EXT_INC) \
                -IAPI/EGL/Include -IInclude -Isrc/bcdec -Isrc/vkd3d/Include -Isrc/mingw-w64/Include \
                -I$(PREFIX)/include -Wno-unused-function -Wno-unused-variable
VKD3D_LIBS   ?= -lvkd3d-shader
D3D_LIBS     := -L$(PREFIX)/lib $(VKD3D_LIBS) $(SPV_LIBS) -ldl -lm

# ---- install ----
INSTALL_DIR ?= $(PREFIX)/lib/mali-wsi
SCRIPTS_DIR := Scripts
MALI_LOAD   := $(SCRIPTS_DIR)/mali-load

.PHONY: all d3d d3dtest dxgitest vulkan bcshaders glu glut glfw gbm drm drm-sink dri gles gles1 egl gl cl vg vginfo vgtest protocols install clean

all: vulkan gbm drm dri gles gles1 egl gl glu glut glfw cl vg vginfo vgtest protocols

d3d:    $(D3D_OUT)
d3dtest: $(D3D_TEST)
dxgitest: $(BIN)/dxgitest

$(BIN)/dxgitest: $(D3D_DIR)/Tools/dxgitest.cpp $(D3D_OUT) $(D3D_DIR)/Include/dxgi_so.h
	@mkdir -p $(BIN)
	$(CXX) $(CXXFLAGS) -std=c++17 -I$(D3D_DIR)/Include -I$(PREFIX)/include $< -o $@ \
		$(LDFLAGS) -Wl,-rpath,'$$ORIGIN/../$(BUILD)' -ld3dc10 -L$(PREFIX)/lib -lX11
vulkan: $(VK_OUT)
glu:    $(GLU_OUT)
glut:   $(GLUT_OUT)
glfw:   $(GLFW_OUT)
gbm:    $(GBM_OUT)
drm:    $(DRM_OUT) drm-sink
dri:    $(DRI_OUT)
gles:   $(GLES_OUT)
gles1:  $(GLES_CM_OUT)
egl:    $(EGL_OUT)
gl:     $(GL_OUT)
cl:     $(CL_OUT)
vg:     $(VG_OUT)
vginfo: $(VG_INFO)
vgtest: $(VG_TEST)
protocols: $(EGL_GEN_H) $(EGL_GEN_C)

$(VK_BC_OBJ): $(VK_BC_SRC) $(VK_BC_HDRS)
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(VK_CXXFLAGS) $(VK_BC_DEFS) -c $< -o $@

$(VK_OUT): $(VK_SRC) $(VK_DEPS) $(VK_WL_SRC) $(VK_WL_HDR) $(VK_BC_OBJ)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(VK_CFLAGS) $(VK_FLAGS) -shared -Wl,-soname,libvulkan.so.1 \
		$(VK_SRC) $(VK_WL_SRC) $(VK_BC_OBJ) -o $@ $(LDFLAGS) $(VK_LIBS)
	@if $(NM) -D --undefined-only $@ | grep -q ' vkdtc_'; then \
		echo "error: unresolved vkdtc_* symbols in $@ (vkdt_impl.o not linked?)"; rm -f $@; exit 1; fi
	@if $(NM) -D --undefined-only $@ | grep -E ' (_Z|__cxa_|__gxx_)' | grep -v '@LIBC' | grep -q .; then \
		echo "error: $@ pulls in the C++ runtime (std::string/map/mutex/new in vkdt code?)"; \
		$(NM) -D --undefined-only $@ | grep -E ' (_Z|__cxa_|__gxx_)' | grep -v '@LIBC'; rm -f $@; exit 1; fi
	cp $(VK_OUT) $(BUILD)/libvulkan.so
	@ls $(VK_BC_DIR)/*_dec.spv >/dev/null 2>&1 || \
		echo "note: BCn emulation stays off until the shaders exist: make bcshaders"

$(BUILD)/vkdt_dump: $(VK_DIR)/Include/vk_desktop_texture.h $(VK_DIR)/Include/vk_astc_glsl.h
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -std=c++17 -Wno-pragma-once-outside-header -DVKDT_GLSL_ONLY -DVKDT_DUMP_GLSL_MAIN \
		-x c++ $< -o $@ $(LDFLAGS)

$(VK_BC_GLSL)/stamp: $(BUILD)/vkdt_dump
	@mkdir -p $(VK_BC_GLSL)
	$(BUILD)/vkdt_dump $(VK_BC_GLSL) >/dev/null
	@touch $@

$(VK_BC_GLSL)/%.comp: $(VK_BC_GLSL)/stamp ;

$(VK_BC_DIR)/%.spv: $(VK_BC_GLSL)/%.comp
	@mkdir -p $(@D)
	$(GLSLC) -O --target-env=vulkan1.1 $< -o $@

bcshaders: $(VK_BC_SPV)

$(BUILD)/glu/%.o: %.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(GLU_CFLAGS) -MMD -MP -c $< -o $@

$(GLU_OUT): $(GLU_OBJ) | $(GL_OUT)
	$(CC) $(LDFLAGS) -shared -Wl,-soname,libGLU.so.1 $^ -o $@ -lGL -lm
	cp $(GLU_OUT) $(BUILD)/libGLU.so

$(BUILD)/glut/%.o: %.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(GLUT_CFLAGS) -MMD -MP -c $< -o $@

$(GLUT_OUT): $(GLUT_OBJ) | $(GL_OUT)
	$(CC) $(LDFLAGS) -shared -Wl,-soname,libglut.so.3 $^ -o $@ -lGL -lX11 -lm -ldl
	cp $(GLUT_OUT) $(BUILD)/libglut.so

$(GLFW_OUT): $(GLFW_SRC) $(wildcard src/glfw/include/GLFW/*.h) | $(EGL_OUT)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(GLFW_CFLAGS) -shared -Wl,-soname,libglfw.so.3 $(GLFW_SRC) -o $@ $(LDFLAGS) $(GLFW_LIBS)
	cp $(GLFW_OUT) $(BUILD)/libglfw.so

$(GBM_OUT): $(GBM_SRC)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(GBM_DEFS) -shared -Wl,-soname,libgbm.so.1 $^ -o $@ $(LDFLAGS) -ldl -lnativewindow
	cp $(GBM_OUT) $(BUILD)/libgbm.so

$(DRM_OUT): $(DRM_SRC)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(DRM_CFLAGS) -shared -Wl,-soname,libdrm.so.2 $^ -o $@ $(LDFLAGS) -ldl 
	cp $(DRM_OUT) $(BUILD)/libdrm.so
$(DRM_SINK_OUT): API/drm/Sinks/libdrm_ahb_log.c
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(DRM_CFLAGS) -shared -fPIC -Wl,-soname,libdrm_ahb_log.so $< -o $@

drm-sink: $(DRM_SINK_OUT)

$(DRI_OUT): $(DRI_SRC) $(DRI_DEPS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(DRI_CFLAGS) -shared $(DRI_SRC) -o $@ $(LDFLAGS) -ldl -lpthread -lnativewindow

$(GLES_BCN_OBJ): $(GLES_BCN_SRC) $(GLES_BCN_HDRS)
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(GLES_BCN_CXXFLAGS) -c $< -o $@

$(GLES_OUT): $(GLES_SRC) $(GLES_DEPS) $(GLES_EXT_OBJ) $(GLES_BCN_OBJ)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(GLES_CFLAGS) -shared -Wl,-soname,libGLESv2.so $< $(GLES_EXT_OBJ) $(GLES_BCN_OBJ) -o $@ $(LDFLAGS) $(GLES_LIBS)
	@if $(NM) -D --undefined-only $@ | grep -E $(GLES_RT_PATTERN) | grep -v -E '__cxa_(atexit|finalize)|@LIBC' | grep -q .; then \
		echo "error: $@ imports bcn_*/C++ runtime symbols (libc++ would be needed at load time):"; \
		$(NM) -D --undefined-only $@ | grep -E $(GLES_RT_PATTERN) | grep -v -E '__cxa_(atexit|finalize)|@LIBC'; rm -f $@; exit 1; fi
	@if $(NM) -D --defined-only $@ | grep -E ' [TWi] (_Znwm|_Znam|_ZdlPv|_ZdaPv|_ZdlPvm|_ZdaPvm)$$' | grep -q .; then \
		echo "error: $@ exports operator new/delete (would interpose the host's allocator)"; rm -f $@; exit 1; fi
	cp $(GLES_OUT) $(BUILD)/libGLESv2.so
	cp $(GLES_OUT) $(BUILD)/libGLESv3.so
	cp $(GLES_OUT) $(BUILD)/libGLESv3.so.3

$(GLES_CM_OUT): $(GLES_CM_SRC) $(GLES_DEPS) $(GLES_EXT_OBJ) $(GLES_BCN_OBJ)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(GLES_CM_CFLAGS) -shared -Wl,-soname,libGLESv1_CM.so $< $(GLES_EXT_OBJ) $(GLES_BCN_OBJ) -o $@ $(LDFLAGS) $(GLES_LIBS)
	@if $(NM) -D --undefined-only $@ | grep -E $(GLES_RT_PATTERN) | grep -v -E '__cxa_(atexit|finalize)|@LIBC' | grep -q .; then \
		echo "error: $@ imports bcn_*/C++ runtime symbols (libc++ would be needed at load time):"; \
		$(NM) -D --undefined-only $@ | grep -E $(GLES_RT_PATTERN) | grep -v -E '__cxa_(atexit|finalize)|@LIBC'; rm -f $@; exit 1; fi
	@if $(NM) -D --defined-only $@ | grep -E ' [TWi] (_Znwm|_Znam|_ZdlPv|_ZdaPv|_ZdlPvm|_ZdaPvm)$$' | grep -q .; then \
		echo "error: $@ exports operator new/delete (would interpose the host's allocator)"; rm -f $@; exit 1; fi
	cp $(GLES_CM_OUT) $(BUILD)/libGLESv1_CM.so

define WL_CLIENT_RULE
$$(WL_GEN)/$(1)-client.h: $(2)
	@mkdir -p $$(@D)
	$$(SCANNER) client-header $$< $$@

$$(WL_GEN)/$(1)-protocol.c: $(2)
	@mkdir -p $$(@D)
	$$(SCANNER) private-code $$< $$@
endef

$(foreach p,$(WL_CLIENT_PROTOS),\
  $(eval $(call WL_CLIENT_RULE,$(word 1,$(subst =, ,$(p))),$(word 2,$(subst =, ,$(p))))))

$(WL_GEN)/wayland-drm-server-protocol.h: $(DRM_XML)
	@mkdir -p $(@D)
	$(SCANNER) server-header $< $@

$(WL_GEN)/wayland-drm-protocol.c: $(DRM_XML)
	@mkdir -p $(@D)
	$(SCANNER) private-code $< $@

$(BUILD)/egl/%.o: $(EGL_DIR)/Scripts/%.c $(EGL_DEPS) | $(EGL_GEN_H)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(EGL_CFLAGS) -c $< -o $@

$(BUILD)/egl/%.o: $(WL_GEN)/%.c | $(EGL_GEN_H)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(EGL_CFLAGS) -c $< -o $@

$(EGL_OUT): $(EGL_OBJ)
	@mkdir -p $(BUILD)
	$(CC) $(LDFLAGS) -shared -Wl,-soname,libEGL.so.1 $^ -o $@ $(EGL_LIBS)
	cp $(EGL_OUT) $(BUILD)/libEGL.so

# ---- GL core ----
$(GL_SHIM_OBJ): $(GL_SRC) $(GL_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(GL_CFLAGS) -c $< -o $@

$(GL_BRIDGE_OBJ): $(GL_BRIDGE_SRC) $(GL_EXT_DIR)/Include/gl_desktop_texture.h
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(GL_CXXFLAGS) -c $< -o $@

$(GL_GLSLANG_OBJ): $(GL_GLSLANG_SRC)
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(GL_CXXFLAGS) -c $< -o $@

# ---- GL extensions ----
$(BUILD)/gl_ext/%.o: $(GL_EXT_DIR)/Scripts/%.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(GL_CFLAGS) -c $< -o $@

$(GL_OUT): $(GL_SHIM_OBJ) $(GL_EXT_OBJ) $(GL_BRIDGE_OBJ) $(GL_GLSLANG_OBJ) | $(EGL_OUT)
	@mkdir -p $(BUILD)
	$(CXX) $(LDFLAGS) -shared -Wl,-soname,libGL.so.1 $^ -o $@ $(GL_LIBS)
	ln -sf libGL.so.1 $(BUILD)/libGL.so
	ln -sf libGL.so.1 $(BUILD)/libGLX.so
	ln -sf libGL.so.1 $(BUILD)/libGLX.so.0
	ln -sf libGL.so.1 $(BUILD)/libOpenGL.so
	ln -sf libGL.so.1 $(BUILD)/libOpenGL.so.0

$(CL_LIST_H) $(CL_MAP): $(CL_SRC)
	@mkdir -p $(@D)
	@printf '%s\n' \
		'#!/bin/sh' \
		'set -e' \
		'LIB="$$1"; LIST_H="$$2"; MAP_F="$$3"' \
		'"$(NM)" -D --defined-only "$$LIB" | grep -E " T cl[A-Z]" | sed -E "s/.* T (cl[A-Za-z0-9_]+).*/X(\1)/" | sort -u > "$$LIST_H"' \
		'echo "OpenCL symbols found: $$(wc -l < "$$LIST_H")"' \
		'emit() {' \
		'  ver="$$1"; prev="$$2"; shift 2' \
		'  echo "$$ver {"' \
		'  echo "  global:"' \
		'  for s in "$$@"; do grep -qxF "X($$s)" "$$LIST_H" && echo "    $$s;"; done' \
		'  if [ -n "$$prev" ]; then echo "} $$prev;"; else echo "};"; fi' \
		'}' \
		'{' \
		'  emit OPENCL_1.0 "" clGetPlatformIDs clGetPlatformInfo clGetDeviceIDs clGetDeviceInfo clCreateContext clCreateContextFromType clRetainContext clReleaseContext clGetContextInfo clCreateCommandQueue clRetainCommandQueue clReleaseCommandQueue clGetCommandQueueInfo clCreateBuffer clRetainMemObject clReleaseMemObject clGetSupportedImageFormats clGetMemObjectInfo clGetImageInfo clCreateSampler clRetainSampler clReleaseSampler clGetSamplerInfo clCreateProgramWithSource clCreateProgramWithBinary clRetainProgram clReleaseProgram clBuildProgram clUnloadCompiler clGetProgramInfo clGetProgramBuildInfo clCreateKernel clCreateKernelsInProgram clRetainKernel clReleaseKernel clSetKernelArg clGetKernelInfo clGetKernelWorkGroupInfo clWaitForEvents clGetEventInfo clRetainEvent clReleaseEvent clGetEventProfilingInfo clFlush clFinish clEnqueueReadBuffer clEnqueueWriteBuffer clEnqueueCopyBuffer clEnqueueReadImage clEnqueueWriteImage clEnqueueCopyImage clEnqueueCopyImageToBuffer clEnqueueMapBuffer clEnqueueMapImage clEnqueueUnmapMemObject clEnqueueNDRangeKernel clEnqueueTask clEnqueueNativeKernel clEnqueueMarker clEnqueueWaitForEvents clEnqueueBarrier clGetExtensionFunctionAddress' \
		'  emit OPENCL_1.1 OPENCL_1.0 clCreateSubBuffer clSetMemObjectDestructorCallback clEnqueueReadBufferRect clEnqueueWriteBufferRect clEnqueueCopyBufferRect clCreateUserEvent clSetUserEventStatus clSetEventCallback clGetGLObjectInfo clGetGLTextureInfo clEnqueueAcquireGLObjects clEnqueueReleaseGLObjects clCreateEventFromGLsyncKHR' \
		'  emit OPENCL_1.2 OPENCL_1.1 clCreateSubDevices clRetainDevice clReleaseDevice clCreateImage clCreateProgramWithBuiltInKernels clCompileProgram clLinkProgram clUnloadPlatformCompiler clGetKernelArgInfo clEnqueueFillBuffer clEnqueueFillImage clEnqueueMigrateMemObjects clEnqueueMarkerWithWaitList clEnqueueBarrierWithWaitList clGetExtensionFunctionAddressForPlatform' \
		'  emit OPENCL_2.0 OPENCL_1.2 clCreateCommandQueueWithProperties clCreatePipe clGetPipeInfo clSVMAlloc clSVMFree clEnqueueSVMFree clEnqueueSVMMemcpy clEnqueueSVMMemFill clEnqueueSVMMap clEnqueueSVMUnmap clCreateSamplerWithProperties clSetKernelArgSVMPointer clSetKernelExecInfo clEnqueueSVMigrateMem' \
		'  emit OPENCL_2.1 OPENCL_2.0 clSetDefaultDeviceCommandQueue clGetDeviceAndHostTimer clGetHostTimer clCreateProgramWithIL clCloneKernel clGetKernelSubGroupInfo clEnqueueSVMMigrateMem' \
		'  emit OPENCL_2.2 OPENCL_2.1 clSetProgramReleaseCallback clSetProgramSpecializationConstant' \
		'  emit OPENCL_3.0 OPENCL_2.2 clCreateBufferWithProperties clCreateImageWithProperties clSetContextDestructorCallback' \
		'} > "$$MAP_F"' \
		> "$(CL_GEN_SH)"
	@chmod +x "$(CL_GEN_SH)"
	@"$(CL_GEN_SH)" "$(MALI_CL_LIB)" "$(CL_LIST_H)" "$(CL_MAP)"

$(CL_OUT): $(CL_SRC) $(CL_LIST_H) $(CL_MAP)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(CL_CFLAGS) -fvisibility=hidden -shared \
		-Wl,-soname,libOpenCL.so -Wl,--version-script=$(CL_MAP) \
		$< -o $@ $(LDFLAGS) $(CL_LIBS)
	cp $(CL_OUT) $(BUILD)/libOpenCL.so

$(BUILD)/vg/%.o: %.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(VG_CFLAGS) -MMD -MP -c $< -o $@

$(VG_OUT): $(VG_OBJ) | $(GLES_OUT) $(EGL_OUT)
	@test -n "$(VG_SRC)" || { echo "error: no sources in $(VG_DIR)/Scripts (libOpenVG_shim.c missing)"; exit 1; }
	@mkdir -p $(BUILD)
	$(CC) $(LDFLAGS) -shared -Wl,-soname,libOpenVG.so.1 $^ -o $@ $(VG_LIBS)
	cp $(VG_OUT) $(BUILD)/libOpenVG.so

$(VG_INFO): $(VG_INFO_SRC) $(VG_OUT) $(wildcard $(VG_DIR)/include/VG/*.h)
	@mkdir -p $(BIN)
	$(CC) $(CFLAGS) -I$(VG_DIR)/include -DSHVG_VERSION='"$(VG_VERSION_STR)"' $< -o $@ \
		$(LDFLAGS) -Wl,-rpath,'$$ORIGIN/../$(BUILD)' -lOpenVG -lEGL -lm

$(VG_TEST): $(VG_TEST_SRC) $(VG_OUT) $(wildcard $(VG_DIR)/include/VG/*.h)
	@mkdir -p $(BIN)
	$(CC) $(CFLAGS) -I$(VG_DIR)/include -DSHVG_VERSION='"$(VG_VERSION_STR)"' $< -o $@ \
		$(LDFLAGS) -Wl,-rpath,'$$ORIGIN/../$(BUILD)' -lOpenVG -lEGL -lGLESv2 -lm

$(D3D_GEN_H): $(MALI_GL_LIB)
	@mkdir -p $(@D)
	@{ printf '%s\n' '// generated by make from: nm -D $(MALI_GL_LIB) - do not edit, do not commit' '#pragma once' \
		'#define D3DC_MALI_SYMBOLS(X) \'; \
	   $(NM) -D --defined-only $(MALI_GL_LIB) | grep -E ' [TW] (gl|egl)[A-Z]' \
		| sed -E 's/.* [TW] ((gl|egl)[A-Za-z0-9_]+).*/  X(\1) \\/' | LC_ALL=C sort -u; \
	   echo ''; } > $@
	@n=$$(grep -c 'X(' $@); echo "d3dc_gl_calls.h: $$n symbols from $(MALI_GL_LIB)"; \
		test "$$n" -gt 1 || { rm -f $@; echo "error: no gl/egl symbols in $(MALI_GL_LIB)"; exit 1; }

$(D3D_OUT): $(D3D_SRC) $(D3D_DEPS)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $(D3D_CXXFLAGS) -shared -Wl,-soname,libd3dc10.so -Wl,--no-undefined \
		$< -o $@ $(LDFLAGS) $(D3D_LIBS)

$(D3D_TEST): $(D3D_TEST_SRC) $(D3D_OUT) $(D3D_DIR)/Include/d3dc_so.h
	@mkdir -p $(BIN)
	$(CXX) $(CXXFLAGS) -std=c++17 -I$(D3D_DIR)/Include -Isrc/vkd3d/Include -I$(PREFIX)/include $< -o $@ \
		$(LDFLAGS) -Wl,-rpath,'$$ORIGIN/../$(BUILD)' -ld3dc10 -L$(PREFIX)/lib $(VKD3D_LIBS) -ldl

install: all
	@mkdir -p $(INSTALL_DIR)
	@echo "Installing libraries to $(INSTALL_DIR)..."
	@for f in $(BUILD)/*.so $(BUILD)/*.so.*; do \
		[ -e "$$f" ] || continue; \
		install -m 644 "$$f" "$(INSTALL_DIR)/"; \
	done
	@install -m 755 $(MALI_LOAD) $(BIN)/mali-load
	@echo "Installed mali-load to $(BIN)/mali-load"
	@echo "Libraries in $(INSTALL_DIR)"
	@echo "Add to your shell:  export MALI_LOADERS=$(INSTALL_DIR)"

install-script:
	@mkdir -p $(BIN)
	install -m 755 $(MALI_LOAD) $(BIN)/mali-load
	@echo "Installed mali-load to $(BIN)/mali-load"

uninstall:
	@rm -rf $(INSTALL_DIR)
	@rm -f $(BIN)/mali-load
	@echo "Uninstalled"

clean:
	rm -rf $(BUILD) $(BIN)

-include $(GLU_OBJ:.o=.d) $(GLUT_OBJ:.o=.d) $(VG_OBJ:.o=.d)