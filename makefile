UNAME_S := $(shell uname -s)
# use "make" to build for linux
# use "make debug" or "make DEBUG=TRUE" to build a debug executable for linux
# use "make ARCH=win32" or "make ARCH=win64" to build for windows
# Interesting targets (in addition to the default 'all'):
#  - debug
#  - clean
#  - distrib
#  - doc
#  - deb_pkg, appimage (Linux release packages)
# Supported variables:
#  - ARCH = (linux|win32|win64|macos)
#  - CXX (default = g++)
#  - CFLAGS
#  - LDFLAGS
#  - KONCPC_MODERN_UI=0 (no window), HARDEN=1 and SANITIZE=address,undefined
#    (checking builds, see below)

# Package/archive name version (tarballs, .deb, .dmg).  Derived from the same
# single source of truth as KONCPC_VERSION below — see the comment there — so a
# release artefact can never be named a different version than the binary
# inside it.  Still overridable on the command line for debian packaging.
# Lazy (=, not :=) because KONCPC_VERSION is computed further down this file.
VERSION = $(if $(KONCPC_VERSION),$(KONCPC_VERSION),latest)

LAST_BUILD_IN_DEBUG = $(shell [ -e .debug ] && echo 1 || echo 0)

ifeq ($(UNAME_S),Darwin)
ARCH ?= macos
else
ARCH ?= linux
endif

COMMON_CFLAGS ?= 

USE_VENDORED_SDL ?= 1
SDL_VENDOR_DIR = vendor/SDL
SDL_VENDOR_BUILD = $(SDL_VENDOR_DIR)/install
SDL_VENDOR_INCLUDE = -I$(SDL_VENDOR_DIR)/include
SDL_VENDOR_LIBS = -L$(SDL_VENDOR_BUILD)/lib -lSDL3

ifeq ($(ARCH),win64)
# Rename main to SDL_main to solve the "undefined reference to `SDL_main'".
# Do not make an error of old-style-cast or zero-as-null-pointer-constant on
# msys2 as vendor headers trigger these warnings.
COMMON_CFLAGS = -DWINDOWS -D_POSIX_C_SOURCE=200809L
WARN_SUPPRESS = -Wno-error=old-style-cast -Wno-error=zero-as-null-pointer-constant
PLATFORM=windows
MINGW_PATH=/mingw64
else ifeq ($(ARCH),win32)
COMMON_CFLAGS = -DWINDOWS -D_POSIX_C_SOURCE=200809L
WARN_SUPPRESS = -Wno-error=old-style-cast -Wno-error=zero-as-null-pointer-constant
PLATFORM=windows
MINGW_PATH=/mingw32
else ifeq ($(ARCH),linux)
PLATFORM=linux
else ifeq ($(ARCH),macos)
# Yes that's weird, but the build on macos works the same way as on linux
PLATFORM=linux
WARN_SUPPRESS = -Wno-error=old-style-cast -Wno-error=zero-as-null-pointer-constant -Wno-error=missing-braces -Wno-error=deprecated-declarations -Wno-error=self-assign -Wno-error=vla-cxx-extension
LDFLAGS += -framework Cocoa
# The oldest macOS the app runs on. Exported, so every compile and link make
# runs (the C tools, gtest, the bench and sim rigs too) targets it, and passed
# explicitly to the main compile and link lines below. The bundle's
# LSMinimumSystemVersion is read back from the binary (macos_bundle), and
# vendor/SDL must be built for the same target (scripts/build-sdl.sh, CI's
# macos-setup action), or it would be the library that refuses to load.
MACOSX_DEPLOYMENT_TARGET ?= 13.0
export MACOSX_DEPLOYMENT_TARGET
MACOS_MIN_FLAG = -mmacosx-version-min=$(MACOSX_DEPLOYMENT_TARGET)
LDFLAGS += $(MACOS_MIN_FLAG)
# A call to an API newer than the target must be guarded (@available /
# __builtin_available); these say where one is not.
MACOS_AVAILABILITY_WARNINGS = -Wunguarded-availability -Wunguarded-availability-new
else
$(error Unknown ARCH. Supported ones are linux, win32 and win64.)
endif

# macOS code signing macro: $(1) = target, $(2) = extra flags (e.g. --deep)
define SIGN_MACOS
@xattr -cr $(1) 2>/dev/null || true
@if security find-identity -v -p codesigning | grep -q "Developer ID Application"; then \
	codesign --force $(2) --options runtime -s "Developer ID Application" $(1); \
	echo "Signed $(1) with Developer ID"; \
else \
	codesign --force $(2) -s - $(1); \
	echo "Ad-hoc signed $(1)"; \
fi
endef

ifeq ($(PLATFORM),windows)
TARGET = koncepcja.exe
TEST_TARGET = test_runner.exe
COMMON_CFLAGS += -DWINDOWS
else
prefix = /usr/local
TARGET = koncepcja
TEST_TARGET = test_runner
endif

PKG_SDL_CFLAGS=`pkg-config --cflags sdl3`
PKG_SDL_LIBS=`pkg-config --libs sdl3`
# SDL_image optional support removed; PNG loads via libpng
# Resolve the vendored SDL via WORKSPACE-RELATIVE paths, not pkg-config.
# pkg-config reads the install's sdl3.pc, whose baked-in ABSOLUTE prefix breaks
# whenever the checkout moves: the konCePCja -> koncepcja_v5 repo rename left a
# stale cached prefix (/home/runner/work/konCePCja/...) that no longer exists on
# the case-sensitive Linux runner, so pkg-config --cflags sdl3 returned a bogus
# -I and every SDL3/*.h include failed (the Linux + Coverage CI red). The
# submodule headers and the built lib are always at these workspace-relative
# locations, immune to renames. USE_VENDORED_SDL=0 opts back into pkg-config.
ifeq ($(USE_VENDORED_SDL),1)
PKG_SDL_CFLAGS=$(SDL_VENDOR_INCLUDE)
PKG_SDL_LIBS=$(SDL_VENDOR_LIBS)
ifeq ($(ARCH),macos)
LDFLAGS += -Wl,-rpath,@executable_path/$(SDL_VENDOR_BUILD)/lib
endif
ifeq ($(ARCH),linux)
LDFLAGS += -Wl,-rpath,'$$ORIGIN/$(SDL_VENDOR_BUILD)/lib'
endif
endif
# macOS: libpng and libjpeg-turbo built static for MACOSX_DEPLOYMENT_TARGET by
# scripts/build-macos-deps.sh. Homebrew's are built for the machine that
# installed them (macOS 26+), and a bundle carrying them does not load on the
# oldest macOS the app claims. With the prefix there they are linked from it,
# ahead of Homebrew; FreeType is not linked on macOS (ImGui rasterises with
# stb_truetype, IMGUI_ENABLE_FREETYPE is off), and zlib is macOS's. Without
# it a development build falls back to Homebrew; a release build stops.
# A prefix with only some of it (an interrupted copy, a hand edit) or built
# for another target stops the build with what is wrong, rather than linking
# half of it and Homebrew for the rest.
ifeq ($(ARCH),macos)
MACOS_DEPS ?= vendor/macos-deps/install
MACOS_DEPS_FOUND := $(wildcard $(MACOS_DEPS)/lib/libpng16.a $(MACOS_DEPS)/lib/libjpeg.a)
ifeq ($(words $(MACOS_DEPS_FOUND)),2)
MACOS_DEPS_TARGET := $(shell sed -n 's/^target //p' $(MACOS_DEPS)/VERSIONS 2>/dev/null)
ifneq ($(MACOS_DEPS_TARGET),$(MACOSX_DEPLOYMENT_TARGET))
$(error $(MACOS_DEPS) was built for macOS '$(MACOS_DEPS_TARGET)' (its VERSIONS file), not $(MACOSX_DEPLOYMENT_TARGET): rerun scripts/build-macos-deps.sh with MACOSX_DEPLOYMENT_TARGET=$(MACOSX_DEPLOYMENT_TARGET))
endif
HAVE_MACOS_DEPS := 1
else ifneq ($(MACOS_DEPS_FOUND),)
$(error $(MACOS_DEPS) is incomplete (found only $(notdir $(MACOS_DEPS_FOUND)); it needs libpng16.a and libjpeg.a): rerun scripts/build-macos-deps.sh)
else ifeq ($(KONCPC_RELEASE_BUILD),1)
$(error A macOS release build links libpng and libjpeg-turbo built for macOS $(MACOSX_DEPLOYMENT_TARGET): run scripts/build-macos-deps.sh)
endif
endif
ifeq ($(HAVE_MACOS_DEPS),1)
IPATHS = -Isrc/ -isystem vendor/imgui -isystem vendor/imgui/backends -isystem vendor/msf_gif -isystem vendor/ImGuiColorTextEdit -isystem vendor/portable-file-dialogs -isystem $(MACOS_DEPS)/include $(PKG_SDL_CFLAGS)
LIBS = $(PKG_SDL_LIBS) $(MACOS_DEPS)/lib/libpng16.a -lz
else
IPATHS = -Isrc/ -isystem vendor/imgui -isystem vendor/imgui/backends -isystem vendor/msf_gif -isystem vendor/ImGuiColorTextEdit -isystem vendor/portable-file-dialogs `pkg-config --cflags freetype2` $(PKG_SDL_CFLAGS) `pkg-config --cflags libpng` `pkg-config --cflags zlib`
LIBS = $(PKG_SDL_LIBS) `pkg-config --libs freetype2` `pkg-config --libs libpng` `pkg-config --libs zlib`
endif
ifeq ($(PLATFORM),windows)
LIBS += -lws2_32 -luuid -lwinmm -lwinhttp
else ifeq ($(ARCH),linux)
endif
CXX ?= g++
COMMON_CFLAGS += -fPIC

# Optional libjpeg support for AVI recording
# jpeg-turbo on macOS is keg-only, so check both default and homebrew paths
# JPEG_LIB is overridable: the Debian package links libjpeg statically, because
# its soname differs between Debian (libjpeg.so.62) and Ubuntu (libjpeg.so.8).
JPEG_LIB ?= -ljpeg
ifeq ($(HAVE_MACOS_DEPS),1)
HAS_LIBJPEG := 1
COMMON_CFLAGS += -DHAS_LIBJPEG
LIBS += $(MACOS_DEPS)/lib/libjpeg.a
else
BREW := $(shell which brew 2>/dev/null)
ifneq ($(BREW),)
JPEG_PREFIX := $(shell $(BREW) --prefix jpeg-turbo 2>/dev/null)
ifeq ($(JPEG_PREFIX),)
JPEG_PREFIX := $(shell $(BREW) --prefix libjpeg-turbo 2>/dev/null)
endif
endif
ifneq ($(JPEG_PREFIX),)
HAS_LIBJPEG := $(shell test -f $(JPEG_PREFIX)/include/jpeglib.h && echo 1)
ifeq ($(HAS_LIBJPEG),1)
COMMON_CFLAGS += -DHAS_LIBJPEG -I$(JPEG_PREFIX)/include
LIBS += -L$(JPEG_PREFIX)/lib $(JPEG_LIB)
endif
else
# Fallback: test whether the compiler can actually find and preprocess jpeglib.h
# Use printf with octal \043 for '#' to avoid shell escaping issues
HAS_LIBJPEG := $(shell printf '\043include <jpeglib.h>' | $(CXX) -x c++ -E - >/dev/null 2>&1 && echo 1)
ifeq ($(HAS_LIBJPEG),1)
COMMON_CFLAGS += -DHAS_LIBJPEG
LIBS += $(JPEG_LIB)
endif
endif
endif

ifneq (,$(findstring g++,$(CXX)))
LIBS += -lstdc++fs
endif

# libcurl for M4 Board HTTP support (skip on Windows to avoid DLL bloat)
ifneq ($(PLATFORM),windows)
HAS_LIBCURL := $(shell pkg-config --exists libcurl 2>/dev/null && echo 1 || (curl-config --libs >/dev/null 2>&1 && echo 1))
ifeq ($(HAS_LIBCURL),1)
COMMON_CFLAGS += -DHAS_LIBCURL $(shell pkg-config --cflags libcurl 2>/dev/null || curl-config --cflags 2>/dev/null)
LIBS += $(shell pkg-config --libs libcurl 2>/dev/null || curl-config --libs 2>/dev/null)
endif
endif

ifeq ($(UNAME_S),Darwin)
ifeq ($(ARCH),)
ARCH=macos
endif
endif

ifndef RELEASE
GIT_HASH = $(shell git rev-parse --verify HEAD)
endif

# THE single source of truth for the version: .release-please-manifest.json,
# the file release-please actually bumps on every release.  Never add a second
# copy — the old top-level VERSION file was supposed to be authoritative and
# silently sat at 5.10.0 while shipped releases were at 6.1.0, so every v6
# binary misreported its own version.  CMakeLists.txt parses the same file, and
# test/version_source_test.cpp fails the build if the compiled-in string and
# the manifest ever disagree.
KONCPC_VERSION := $(shell sed -n 's/.*"\."[[:space:]]*:[[:space:]]*"\([0-9][^"]*\)".*/\1/p' .release-please-manifest.json 2>/dev/null | head -1)
ifeq ($(KONCPC_VERSION),)
# Parity with CMakeLists.txt, which FATAL_ERRORs here.  Without this the build
# silently omitted -DKONCPC_VERSION_STRING and produced a binary that could not
# report its own version -- the very failure single-sourcing was meant to end.
# Packaging from a source tarball legitimately has no manifest, so an explicit
# `make VERSION=x.y.z` still wins (linux.yml does exactly that for distrib).
ifeq ($(origin VERSION),command line)
KONCPC_VERSION := $(VERSION)
else
$(error Cannot parse the version from .release-please-manifest.json -- it is the single source of truth (see RELEASING.md).  When building from a source tarball pass VERSION=x.y.z explicitly.)
endif
endif
COMMON_CFLAGS += -DKONCPC_VERSION_STRING=\"v$(KONCPC_VERSION)\"

ifdef APP_PATH
COMMON_CFLAGS += -DAPP_PATH=\"$(APP_PATH)\"
else
$(info Notice: APP_PATH not specified.  Will look for koncepcja.cfg debug-style.  See `README.md` for details. )
endif

ifdef DESTDIR
COMMON_CFLAGS += -DDESTDIR=\"$(DESTDIR)\"
endif

CLANG_FORMAT=clang-format
CLANG_TIDY=clang-tidy
CLANG_CHECKS=modernize-*,performance-*,misc-*,readability-*,-misc-definitions-in-headers,-misc-non-private-member-variables-in-classes,-misc-no-recursion,-modernize-avoid-c-arrays,-modernize-deprecated-headers,-modernize-make-unique,-modernize-use-auto,-modernize-use-default-member-init,-modernize-use-equals-delete,-modernize-use-nodiscard,-modernize-use-trailing-return-type,-modernize-use-using,-performance-unnecessary-value-param,-readability-avoid-const-params-in-decls,-readability-braces-around-statements,-readability-convert-member-functions-to-static,-readability-function-size,-readability-implicit-bool-cast,-readability-implicit-bool-conversion,-readability-isolate-declaration,-readability-magic-numbers,-readability-qualified-auto,-readability-uppercase-literal-suffix,-readability-use-anyofallof

SRCDIR:=src
TSTDIR:=test
# Modern UI gate: see the MODERN_UI_FILES block below. Read here because
# it picks the object directory.
KONCPC_MODERN_UI ?= 1
# The two configurations compile the same sources with different -D flags,
# and make tracks timestamps, not flags: in one directory a UI-off build
# would reuse objects compiled for the GUI (and the reverse). Each gets its
# own object tree, so switching back and forth stays incremental.
ifeq ($(KONCPC_MODERN_UI),1)
OBJDIR:=obj/$(ARCH)
else
OBJDIR:=obj/$(ARCH)-noui
endif
# HARDEN=1: the C++ standard library checks its own preconditions (an index
# past the end of a vector, front() of an empty container, ...) and aborts
# instead of reading or writing out of bounds (beads-p2qa). Both libraries
# are covered: libstdc++ (Linux, MinGW) and libc++ (macOS). It gets its own
# object tree for the same reason as -noui: make does not track flags.
# Before this, the checks only ran where a runner's libstdc++ happened to
# turn them on (ubuntu-26.04, which is how beads-z6jj was found).
ifeq ($(HARDEN),1)
COMMON_CFLAGS += -D_GLIBCXX_ASSERTIONS -D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_DEBUG
OBJDIR:=$(OBJDIR)-harden
endif
# SANITIZE=address,undefined (or thread): the compiler's run-time checkers
# for memory errors, undefined behaviour or data races. Every object and the
# link need the flag, so it gets its own object tree too. A finding ends the
# program: undefined behaviour would otherwise only be printed, and the test
# would still pass.
ifdef SANITIZE
comma := ,
SANITIZE_FLAGS := -fsanitize=$(SANITIZE) -fno-sanitize-recover=all
COMMON_CFLAGS += $(SANITIZE_FLAGS) -fno-omit-frame-pointer
LDFLAGS += $(SANITIZE_FLAGS)
OBJDIR:=$(OBJDIR)-$(subst $(comma),-,$(SANITIZE))
endif
RELEASE_DIR = release
ARCHIVE = koncepcja-$(ARCH)
ARCHIVE_DIR = $(RELEASE_DIR)/$(ARCHIVE)

HTML_DOC:=doc/man.html
GROFF_DOC:=doc/man6/koncepcja.6

MAIN:=$(OBJDIR)/main.o

SOURCES:=$(shell find $(SRCDIR) -name \*.cpp)
MM_SOURCES:=
ifeq ($(ARCH),macos)
MM_SOURCES:=$(shell find $(SRCDIR) -name \*.mm)
endif
HEADERS:=$(shell find $(SRCDIR) -name \*.h)

# Vendored / third-party files — excluded from clang-format and clang-tidy.
# msf_gif.h, TextEditor.{h,cpp}, LanguageDefinitions.cpp and
# portable-file-dialogs.h live under vendor/ now (relocation sweep,
# 2026-07-13) so $(SOURCES)/$(HEADERS) (which only walk $(SRCDIR)) never see
# them in the first place; src/argparse.{cpp,h} stays listed here — see the
# note by VENDOR_TEXTEDITOR_SOURCES below, it is NOT actually a third-party
# library despite the name.
VENDORED_EXCLUDE := src/argparse.cpp src/argparse.h src/compat/% src/m4board_web_assets.h
FORMAT_SOURCES := $(filter-out $(VENDORED_EXCLUDE),$(SOURCES))
FORMAT_HEADERS := $(filter-out $(VENDORED_EXCLUDE),$(HEADERS))

# Vendored ImGuiColorTextEdit .cpp sources (relocated out of src/, so the
# `find $(SRCDIR)` glob above no longer picks them up — add them back
# explicitly, gated the same way MODERN_UI_FILES used to gate them in place).
VENDOR_TEXTEDITOR_SOURCES := vendor/ImGuiColorTextEdit/TextEditor.cpp vendor/ImGuiColorTextEdit/LanguageDefinitions.cpp

# Modern UI gate (P1.5.1 step 4).  KONCPC_MODERN_UI=1 (default) builds the
# Dear ImGui + SDL_GPU UI.  =0 excludes UI-only sources and links a binary
# that always runs the headless loop, as if -H were given (beads-6oa).
# Mirror in CMakeLists.txt (KONCPC_BUILD_MODERN_UI).
# Keep this list in sync with MODERN_UI_FILES in CMakeLists.txt.
MODERN_UI_FILES := imgui_ui imgui_ui_host devtools_ui debug_target_local command_palette workspace_layout ui_symbols
MODERN_UI_SOURCES := $(addprefix $(SRCDIR)/,$(addsuffix .cpp,$(MODERN_UI_FILES)))
#
# The UI-free build is also SDL-free (beads-29zx, decision D5 on beads-cv2): it
# links no SDL library. KONCPC_SDL marks the code that talks to SDL; the files
# in SDL_HOST_FILES are nothing but SDL host code (window, GPU, test window)
# and leave the build with it, as does the native macOS menu. Shared code that
# only needs a clock or a surface goes through host_clock.h / host_surface.h,
# which keep SDL's implementation in the GUI build.
# Keep this list in sync with SDL_HOST_FILES in CMakeLists.txt.
SDL_HOST_FILES := video_host video_gpu test_window
SDL_HOST_SOURCES := $(addprefix $(SRCDIR)/,$(addsuffix .cpp,$(SDL_HOST_FILES)))
ifeq ($(KONCPC_MODERN_UI),1)
COMMON_CFLAGS += -DKONCPC_MODERN_UI -DKONCPC_SDL
# Release builds carry the updater (KONCPC_UPDATER); it needs a window, so the
# UI-free build never has it. Mirror in CMakeLists.txt (KONCPC_RELEASE_BUILD).
ifeq ($(KONCPC_RELEASE_BUILD),1)
COMMON_CFLAGS += -DKONCPC_UPDATER
# On macOS the updater is Sparkle 2 (src/updater_sparkle.mm), fetched into
# vendor/Sparkle by scripts/fetch-sparkle.sh. A release Mac build without it
# would ship with no updater, so it stops here instead.
ifeq ($(ARCH),macos)
SPARKLE_DIR := vendor/Sparkle
ifeq ($(wildcard $(SPARKLE_DIR)/Sparkle.framework),)
$(error A macOS release build needs Sparkle: run scripts/fetch-sparkle.sh)
endif
HAVE_SPARKLE := 1
COMMON_CFLAGS += -DKONCPC_HAVE_SPARKLE -F $(SPARKLE_DIR)
# In the bundle the framework sits in Contents/Frameworks; a binary run from
# the checkout finds it in vendor/Sparkle.
LDFLAGS += -F $(SPARKLE_DIR) -framework Sparkle \
	-Wl,-rpath,@executable_path/../Frameworks \
	-Wl,-rpath,@executable_path/$(SPARKLE_DIR)
endif
endif
# debian/rules sets KONCPC_PACKAGED_DEB=1: the package manager owns that
# install, so the update notice offers "Download the .deb" (update_ui.h).
ifeq ($(KONCPC_PACKAGED_DEB),1)
COMMON_CFLAGS += -DKONCPC_PACKAGED_DEB
endif
IMGUI_SOURCES:=vendor/imgui/imgui.cpp vendor/imgui/imgui_draw.cpp vendor/imgui/imgui_tables.cpp vendor/imgui/imgui_widgets.cpp vendor/imgui/backends/imgui_impl_sdl3.cpp vendor/imgui/backends/imgui_impl_sdlrenderer3.cpp vendor/imgui/backends/imgui_impl_sdlgpu3.cpp
SOURCES += $(VENDOR_TEXTEDITOR_SOURCES)
# Their objects are built by a dedicated relaxed-warnings rule (like ImGui), so
# keep them out of the generic $(OBJECTS_CPP) rule to avoid a double recipe.
VENDORED_TEXTEDITOR := $(addprefix $(OBJDIR)/,$(VENDOR_TEXTEDITOR_SOURCES:.cpp=.o))
else
$(info KONCPC_MODERN_UI=0 — excluding modern UI and SDL host sources; the UI-free binary links no SDL and falls back to IUiHost's null host.)
SOURCES := $(filter-out $(MODERN_UI_SOURCES) $(SDL_HOST_SOURCES),$(SOURCES))
MM_SOURCES :=
IMGUI_SOURCES :=
PKG_SDL_LIBS :=
endif

DEPENDS:=$(foreach file,$(SOURCES:.cpp=.d),$(shell echo "$(OBJDIR)/$(file)"))
MM_DEPENDS:=$(foreach file,$(MM_SOURCES:.mm=.d),$(shell echo "$(OBJDIR)/$(file)"))
OBJECTS_CPP:=$(filter-out $(VENDORED_TEXTEDITOR),$(DEPENDS:.d=.o))
OBJECTS_MM:=$(MM_DEPENDS:.d=.o)
IMGUI_OBJECTS:=$(foreach file,$(IMGUI_SOURCES:.cpp=.o),$(OBJDIR)/$(file))
IMGUI_DEPENDS:=$(IMGUI_OBJECTS:.o=.d)

OBJECTS:=$(OBJECTS_CPP) $(OBJECTS_MM) $(IMGUI_OBJECTS) $(VENDORED_TEXTEDITOR)

# Windows resources: the embedded application icon and the manifest that makes
# the process code page UTF-8.  Without an ICON resource the executable shows
# the generic Windows binary icon in Explorer, the taskbar and Alt-Tab.
# windres ships with the MinGW toolchains used for ARCH=win32 and ARCH=win64.
ifeq ($(PLATFORM),windows)
WINDRES?=windres
WIN_RES:=$(OBJDIR)/resources/koncepcja.res.o
OBJECTS+=$(WIN_RES)
endif

TEST_SOURCES:=$(shell find $(TSTDIR) -name \*.cpp)
TEST_HEADERS:=$(shell find $(TSTDIR) -name \*.h)
TEST_DEPENDS:=$(foreach file,$(TEST_SOURCES:.cpp=.d),$(shell echo "$(OBJDIR)/$(file)"))
TEST_OBJECTS:=$(TEST_DEPENDS:.d=.o)

# The version reaches the compiler as a -D flag, and make cannot see flag
# changes — only file timestamps.  Without this, bumping the version leaves
# every already-built object stale and the binary keeps reporting the OLD
# version (argparse.o prints it, and argparse.cpp itself did not change).  That
# is not hypothetical: it is exactly what happened when this was first wired up.
#
# The stamp holds the current version string and is rewritten *only* when that
# string actually changes, so a real bump forces a full rebuild while ordinary
# builds stay incremental.
VERSION_STAMP := $(OBJDIR)/.version-stamp

# The build hash has the same problem and is worse: nothing about a commit
# touches a source file, so `koncepcja --version` and the startup manifest kept
# reporting the *previous* commit until something else happened to rebuild.
# Only argparse.cpp and kon_cpc_ja.cpp embed it, so scope the rebuild to those.
HASH_STAMP := $(OBJDIR)/.hash-stamp

# Every other switch that changes how things are compiled. Those without an
# object tree of their own (DEBUG, SOLDERED, the updater, coverage, PGO) make
# the objects stale when they change, like the version above. `make debug`
# does not set DEBUG, so its goal counts too. (KONCPC_PACKAGED_DEB is not
# here: debian/rules passes it to its build step but not to `make install`,
# which must not rebuild.)
BUILD_CONFIG := objdir=$(OBJDIR) ui=$(KONCPC_MODERN_UI) harden=$(HARDEN) \
	sanitize=$(SANITIZE) release=$(filter 1,$(KONCPC_RELEASE_BUILD)) \
	debug=$(if $(DEBUG)$(filter debug,$(MAKECMDGOALS))$(filter 1,$(LAST_BUILD_IN_DEBUG)),1) \
	soldered=$(SOLDERED) coverage=$(COVERAGE) pgo=$(PGO_GEN),$(PGO_USE)
CONFIG_STAMP := $(OBJDIR)/.config-stamp

# All configurations link to the same ./koncepcja and ./test_runner. Nothing
# in another object tree need be newer than the binary, so each binary's
# configuration is written down when it is linked, and a different one links
# it again. Outside $(OBJDIR), so that every configuration reads the same
# file.
TARGET_CONFIG := obj/.linked-$(TARGET)-$(ARCH)
TEST_TARGET_CONFIG := obj/.linked-$(TEST_TARGET)-$(ARCH)

# Refresh the stamps while the makefile is read, rewriting one only when its
# value actually changed. Doing it here rather than in a rule with a phony
# prerequisite keeps them ordinary files with honest timestamps, so
# `make -q koncepcja` truthfully answers "is the binary current?". (Bare
# `make -q` always reports out of date, stamps or not: the default goal `all`
# depends on the phony check_deps. Ask about the target you care about.)
$(shell mkdir -p $(OBJDIR))
$(shell printf '%s' '$(KONCPC_VERSION)' | cmp -s - $(VERSION_STAMP) 2>/dev/null \
          || printf '%s' '$(KONCPC_VERSION)' > $(VERSION_STAMP))
$(shell printf '%s' '$(GIT_HASH)' | cmp -s - $(HASH_STAMP) 2>/dev/null \
          || printf '%s' '$(GIT_HASH)' > $(HASH_STAMP))
$(shell printf '%s' '$(BUILD_CONFIG)' | cmp -s - $(CONFIG_STAMP) 2>/dev/null \
          || printf '%s' '$(BUILD_CONFIG)' > $(CONFIG_STAMP))

# The dependency lines below are the first *real* rules in this file, and make
# takes its first real rule as the default goal — without this line a bare
# `make` would build one object and stop. `all` is defined further down
# (conditionally on DEBUG); naming it here is enough.
.DEFAULT_GOAL := all

$(OBJECTS) $(TEST_OBJECTS): $(VERSION_STAMP)
$(MAIN) $(OBJECTS) $(TEST_OBJECTS): $(CONFIG_STAMP)
$(DEPENDS) $(MM_DEPENDS) $(IMGUI_DEPENDS) $(TEST_DEPENDS): $(CONFIG_STAMP)
ifneq ($(shell cat $(TARGET_CONFIG) 2>/dev/null),$(BUILD_CONFIG))
$(TARGET): relink
endif
ifneq ($(shell cat $(TEST_TARGET_CONFIG) 2>/dev/null),$(BUILD_CONFIG))
$(TEST_TARGET): relink
endif
$(OBJDIR)/src/argparse.o $(OBJDIR)/src/kon_cpc_ja.o: $(HASH_STAMP)
# Only these two files read HASH. Defining it for every file would change
# every compile command on each commit, so ccache in CI would miss them all.
ifdef GIT_HASH
$(OBJDIR)/src/argparse.o $(OBJDIR)/src/kon_cpc_ja.o: COMMON_CFLAGS += -DHASH=\"$(GIT_HASH)\"
endif

.PHONY: relink all appimage check_deps clean deb_pkg debian-changelog debug debug_flag distrib doc tags unit_test e2e_test e2e_test_slow install doxygen coverage coverage-report coverage-clean sim sim_headless bench pgo board_only

WARNINGS = -Wall -Wextra -Wzero-as-null-pointer-constant -Wformat=2 -Wold-style-cast -Wmissing-include-dirs -Woverloaded-virtual -Wpointer-arith -Wredundant-decls -Wimplicit-fallthrough
# Tier 1: always-errors even in release (undefined behavior / security critical)
WARN_AS_ERRORS = -Werror=return-type -Werror=format-security -Werror=implicit-fallthrough -Werror=uninitialized -Werror=array-bounds
COMMON_CFLAGS += -std=c++17 $(IPATHS)
DEBUG_FLAGS = -Werror -g -O0 -DDEBUG
RELEASE_FLAGS = -O2 -funroll-loops -ffast-math -fomit-frame-pointer -finline-functions
# Whole-program LTO: measured +6% GUI / +2% headless throughput on the subcycle
# engine and ~24% smaller binary (2026-07-04, beads-fc0b); full suite green under
# it. macOS/clang only for now — MINGW/Linux CI LTO is unverified (tracked
# separately). Release builds only (debug keeps fast, non-LTO links).
ifeq ($(ARCH),macos)
RELEASE_FLAGS += -flto
LDFLAGS += -flto
endif
# Opt-in "soldered board" fast path (see docs/board-performance.md). Replaces the
# pluggable fn-pointer array dispatch with a fixed, inlinable direct-call sequence
# (machine.cpp tick_soldered) — measured ~1.5x throughput under LTO. It TRADES
# AWAY per-device (and cross-language) replaceability and runtime composition, so
# it is OFF by default: the pluggable Device contract is the shipping path.
# Enable with `make SOLDERED=1`.
ifdef SOLDERED
RELEASE_FLAGS += -DSOLDERED
endif
# PGO (profile-guided optimization) for the GUI binary — manual 2-phase flow
# (the `make pgo` target below covers the headless bench only).
# Phase 1 (instrument): make clean && make PGO_GEN=1
#   then TRAIN ON THE SHIPPING ENGINE — the sub-cycle wake tier — on both
#   workloads (plus a short legacy run while engine=0 still exists), headless
#   and uncapped, with a continuous-mode profile file (the %c mmaps the
#   counters and flushes live — REQUIRED here because cleanExit() calls _exit(),
#   which skips LLVM's atexit profile writer):
#   LLVM_PROFILE_FILE="kon-%p-%c.profraw" KONCPC_WAKE=0x3FF \
#     SDL_VIDEODRIVER=dummy ./koncepcja --fps -O system.limit_speed=0 \
#     -O system.engine=1 [-O system.model=3 rom/system.cpr]
#   (Measured 2026-07-09: engine=1-trained PGO buys the sub-cycle GUI +34%/+37%
#   on 6128/Plus and the legacy path keeps its gains from one combined profile;
#   a legacy-only profile does NOT help engine=1.)
# Phase 2 (use): xcrun llvm-profdata merge -o kon.profdata kon-*.profraw
#   then  make clean && make PGO_USE=$PWD/kon.profdata
ifdef PGO_GEN
RELEASE_FLAGS += -fprofile-instr-generate
LDFLAGS += -fprofile-instr-generate
endif
ifdef PGO_USE
RELEASE_FLAGS += -fprofile-instr-use=$(PGO_USE) -Wno-error=profile-instr-out-of-date -Wno-error=profile-instr-unprofiled
LDFLAGS += -fprofile-instr-use=$(PGO_USE)
endif
# Strip symbols in release builds (linker flag; skipped on macOS where it's unsupported by clang)
ifneq ($(ARCH),macos)
RELEASE_FLAGS += -s
endif

ifeq ($(findstring "g++",$(CXX)),"g++")
WARNINGS += -Wlogical-op
RELEASE_FLAGS += -fno-strength-reduce
endif

# Reports need symbols and frames, and neither LTO nor -ffast-math.
ifdef SANITIZE
RELEASE_FLAGS = -O1 -g
LDFLAGS := $(filter-out -flto,$(LDFLAGS))
# GCC sees uninitialized reads in the code the checkers add to its own
# std::regex.
ifeq ($(findstring clang,$(shell $(CXX) --version)),)
WARNINGS += -Wno-maybe-uninitialized
else
# Clang's "undefined" holds this check, GCC's does not. Dear ImGui divides 0
# by 0 on the first frame of a table with proportional columns.
COMMON_CFLAGS += -fno-sanitize=float-cast-overflow
endif
endif

BUILD_FLAGS = $(RELEASE_FLAGS)

debug: BUILD_FLAGS:=$(DEBUG_FLAGS)

ifndef DEBUG
ifeq ($(LAST_BUILD_IN_DEBUG), 1)
FORCED_DEBUG = 1
DEBUG = 1
endif
endif


ifdef DEBUG
BUILD_FLAGS = $(DEBUG_FLAGS)
all: check_deps debug
else
all: check_deps distrib
endif

# gtest doesn't build with warnings flags, hence the COMMON_CFLAGS
# WARN_SUPPRESS and CFLAGS come last so platform defaults and user overrides
# can disable specific warnings triggered by vendor code
ALL_CFLAGS=$(COMMON_CFLAGS) $(MACOS_MIN_FLAG) $(WARNINGS) $(MACOS_AVAILABILITY_WARNINGS) $(WARN_AS_ERRORS) $(WARN_SUPPRESS) $(CFLAGS)

####################################
### Coverage support
####################################
ifdef COVERAGE
ifeq ($(UNAME_S),Darwin)
# LLVM source-based coverage for macOS (clang)
COVERAGE_FLAGS = -fprofile-instr-generate -fcoverage-mapping
else
# gcov-style coverage for Linux (gcc) - compatible with codecov/coveralls.
# -fprofile-update=atomic: the counters are otherwise plain increments, and
# the KCPC tests run several threads through the same lines. Two threads
# updating one counter lose or tear an update, gcov then computes a negative
# branch count, and gcovr stops on it ("Got negative hit value").
COVERAGE_FLAGS = --coverage -fprofile-arcs -ftest-coverage -fprofile-update=atomic
endif
ALL_CFLAGS += $(COVERAGE_FLAGS)
LDFLAGS += $(COVERAGE_FLAGS)
endif

$(MAIN): main.cpp src/koncepcja.h
	@$(CXX) -c $(BUILD_FLAGS) $(ALL_CFLAGS) -o $(MAIN) main.cpp

# -MM leaves out the headers found through -isystem. Our vendored ones change
# with the tree, so for this they are ordinary ones.
dep_flags = $(subst -isystem vendor/,-Ivendor/,$(1))

$(DEPENDS) $(IMGUI_DEPENDS): $(OBJDIR)/%.d: %.cpp
	@echo Computing dependencies for $<
	@mkdir -p `dirname $@`
	@$(CXX) -MM $(call dep_flags,$(BUILD_FLAGS) $(ALL_CFLAGS)) $< | { sed 's#^[^:]*\.o[ :]*#$(OBJDIR)/$*.o $(OBJDIR)/$*.os $(OBJDIR)/$*.d : #g' ; echo "%.h:;" ; echo "" ; } > $@

$(OBJECTS_CPP): $(OBJDIR)/%.o: %.cpp
	@mkdir -p `dirname $@`
	$(CXX) -c $(BUILD_FLAGS) $(ALL_CFLAGS) -o $@ $<

$(MM_DEPENDS): $(OBJDIR)/%.d: %.mm
	@echo Computing dependencies for $<
	@mkdir -p `dirname $@`
	@$(CXX) -MM $(call dep_flags,$(BUILD_FLAGS) $(ALL_CFLAGS)) $< | { sed 's#^[^:]*\.o[ :]*#$(OBJDIR)/$*.o $(OBJDIR)/$*.os $(OBJDIR)/$*.d : #g' ; echo "%.h:;" ; echo "" ; } > $@

$(MM_DEPENDS:.d=.o): $(OBJDIR)/%.o: %.mm
	@mkdir -p `dirname $@`
	$(CXX) -c $(BUILD_FLAGS) $(ALL_CFLAGS) -o $@ $<

# Vendored TextEditor: compile with relaxed warnings (like ImGui).
# ($(VENDORED_TEXTEDITOR) is defined up with the source list, and filtered out
# of $(OBJECTS_CPP) so only this rule builds it.)
$(VENDORED_TEXTEDITOR): $(OBJDIR)/%.o: %.cpp
	@mkdir -p `dirname $@`
	$(CXX) -c $(BUILD_FLAGS) $(COMMON_CFLAGS) $(MACOS_MIN_FLAG) -o $@ $<

$(IMGUI_OBJECTS): $(OBJDIR)/%.o: %.cpp
	@mkdir -p `dirname $@`
	$(CXX) -c $(BUILD_FLAGS) $(COMMON_CFLAGS) $(MACOS_MIN_FLAG) -o $@ $<

debug: debug_flag tags distrib unit_test

debug_flag:
ifdef FORCED_DEBUG
	@echo -e '\n!!!!!!!!!!!\n!! Warning: previous build was in debug - rebuilding in debug.\n!! Use make clean before running make to rebuild in release.\n!!!!!!!!!!!\n'
endif
	@touch .debug

ifeq ($(PLATFORM),linux)
check_deps:
	@pkg-config --cflags sdl3 >/dev/null 2>&1 || (echo "Error: missing dependency SDL3. Try installing libsdl3 development package" && false)
	@pkg-config --version >/dev/null 2>&1 || (echo "Error: missing pkg-config. Try installing pkg-config" && false)
ifneq ($(HAVE_MACOS_DEPS),1)
	@pkg-config --cflags freetype2 >/dev/null 2>&1 || (echo "Error: missing dependency libfreetype. Try installing libfreetype development package (e.g: libfreetype6-dev)" && false)
endif
	@pkg-config --cflags zlib >/dev/null 2>&1 || (echo "Error: missing dependency zlib. Try installing zlib development package (e.g: zlib1g-dev)" && false)
	@pkg-config --cflags libpng >/dev/null 2>&1 || (echo "Error: missing dependency libpng. Try installing libpng development package (e.g: libpng-dev)" && false)
else
# TODO(cpitrat): Implement check_deps for windows build
check_deps:
endif

tags:
	@ctags -R main.cpp src || echo -e "!!!!!!!!!!!\n!! Warning: ctags not found - if you are a developer, you might want to install it.\n!!!!!!!!!!!"

doc: $(HTML_DOC)

$(HTML_DOC): $(GROFF_DOC)
	groff -mandoc -Thtml $< > $@

koncepcja.cfg: koncepcja.cfg.tmpl
	@sed -e 's/__SHARE_PATH__.*//' -e 's/__USER_PATH__.*//' koncepcja.cfg.tmpl > koncepcja.cfg

ifeq ($(PLATFORM),windows)
$(WIN_RES): resources/koncepcja.rc resources/koncepcja.ico resources/koncepcja.manifest
	@mkdir -p `dirname $@`
	$(WINDRES) -I resources -DKONCPC_RC_MANIFEST -O coff -o $@ $<
endif

$(TARGET): $(OBJECTS) $(MAIN) koncepcja.cfg
	$(CXX) $(LDFLAGS) -o $(TARGET) $(OBJECTS) $(MAIN) $(LIBS)
ifeq ($(ARCH),macos)
	$(call SIGN_MACOS,$(TARGET),)
endif
	@mkdir -p obj && printf '%s' '$(BUILD_CONFIG)' > $(TARGET_CONFIG)

ifeq ($(PLATFORM),windows)
DLLS = SDL3.dll libbz2-1.dll libfreetype-6.dll libpng16-16.dll libstdc++-6.dll \
       libwinpthread-1.dll zlib1.dll libglib-2.0-0.dll libgraphite2.dll \
       libharfbuzz-0.dll libiconv-2.dll libintl-8.dll libpcre2-8-0.dll \
			 libbrotlidec.dll libbrotlicommon.dll

distrib: $(TARGET)
	mkdir -p $(ARCHIVE_DIR)
	rm -f $(RELEASE_DIR)/$(ARCHIVE).zip
	cp $(TARGET) $(ARCHIVE_DIR)/
	$(foreach DLL,$(DLLS),[ -f $(MINGW_PATH)/bin/$(DLL) ] && cp $(MINGW_PATH)/bin/$(DLL) $(ARCHIVE_DIR)/ || (echo "$(MINGW_PATH)/bin/$(DLL) doesn't exist" && false);)
	cp $(MINGW_PATH)/bin/libgcc_s_*-1.dll $(ARCHIVE_DIR)/
	cp koncepcja.cfg.tmpl koncepcja.cfg LICENSE.md NOTICE.md README.md $(ARCHIVE_DIR)/
	mkdir -p $(ARCHIVE_DIR)/docs && cp docs/ipc-protocol.md $(ARCHIVE_DIR)/docs/
	cp -r licenses/ $(ARCHIVE_DIR)/
	tools/stage_runtime_files.sh $(ARCHIVE_DIR)
	cd $(RELEASE_DIR) && zip -r $(ARCHIVE).zip $(ARCHIVE)

install: $(TARGET)

else

ifeq ($(ARCH),macos)

ifeq ($(HAVE_SPARKLE),1)
# A binary with the updater starts only beside Sparkle.framework, which the app
# bundle carries and the zip does not. Leave any zip an earlier build made.
distrib: $(TARGET)
	@echo "No macOS zip from a build with the updater: use macos_bundle"
else
# Create a zip with a koncepcja binary and, in lib/, the libraries it loads, so
# that it starts on a Mac that built nothing. Signed ad hoc: rewriting the
# library names breaks the signatures, and Apple silicon refuses to run
# unsigned code. The release workflow signs it again with the Developer ID.
distrib: $(TARGET)
	mkdir -p $(ARCHIVE_DIR)
	rm -f $(RELEASE_DIR)/$(ARCHIVE).zip
	rm -rf $(ARCHIVE_DIR)/lib
	cp $(TARGET) $(ARCHIVE_DIR)/
	tools/macos_bundle_libs.sh $(ARCHIVE_DIR) $(TARGET) $(SDL_VENDOR_BUILD)/lib
	tools/macos_sign_bundle.sh $(ARCHIVE_DIR) -
	tools/macos_bundle_libs.sh --check $(ARCHIVE_DIR) $(TARGET)
	cp -r licenses $(ARCHIVE_DIR)
	tools/stage_runtime_files.sh $(ARCHIVE_DIR) macos
	mkdir -p $(ARCHIVE_DIR)/doc && cp doc/man.html $(ARCHIVE_DIR)/doc/
	cp koncepcja.cfg README.md LICENSE.md NOTICE.md $(ARCHIVE_DIR)
	mkdir -p $(ARCHIVE_DIR)/docs && cp docs/ipc-protocol.md $(ARCHIVE_DIR)/docs/
	cd $(RELEASE_DIR) && zip -r $(ARCHIVE).zip $(ARCHIVE)
endif  # HAVE_SPARKLE

else

SRC_PACKAGE_DIR=$(ARCHIVE_DIR)/koncepcja-$(VERSION)

# The version without the tag's leading "v": linux.yml passes the release tag
# (VERSION=v6.6.0) to name the source tarball, and a Debian version must
# start with a digit.
PKG_VERSION = $(patsubst v%,%,$(VERSION))

# Regenerate debian/changelog from the release version so the source package
# and `dpkg-buildpackage` carry the version release-please cut.
debian-changelog:
	printf 'koncepcja (%s-1) unstable; urgency=medium\n\n  * Release %s. See https://github.com/ikari-pl/konCePCja/releases/tag/v%s\n\n -- Cezar "ikari" Pokorski <cezar@pokor.ski>  %s\n' "$(PKG_VERSION)" "$(PKG_VERSION)" "$(PKG_VERSION)" "$$(date -R)" > debian/changelog

# The Linux release packages (.github/workflows/linux-packages.yml builds
# them on the oldest supported distribution, see INSTALL.md), both written
# to release/linux-packages/:
#   deb_pkg   koncepcja_<version>-1_<amd64|arm64>.deb
#   appimage  konCePCja-<version>-<x86_64|aarch64>.AppImage
LINUX_PKG_DIR = release/linux-packages

# dpkg-buildpackage writes into the parent directory; the .deb is moved next
# to the AppImage, the .buildinfo/.changes stay where they were made.
deb_pkg: debian-changelog
	dpkg-buildpackage -us -uc -b -j$$(nproc)
	mkdir -p $(LINUX_PKG_DIR)
	mv ../koncepcja_$(PKG_VERSION)-1_$$(dpkg --print-architecture).deb $(LINUX_PKG_DIR)/

appimage:
	VERSION=$(PKG_VERSION) scripts/appimage/build-appimage.sh

# Create a debian source package: everything dpkg-buildpackage needs, the
# vendored SDL3 sources included (its build products are left out).
distrib: $(TARGET) debian-changelog
	mkdir -p $(SRC_PACKAGE_DIR)
	rm -fr $(SRC_PACKAGE_DIR)/*
	cp -r src rom resources doc licenses debian vendor $(SRC_PACKAGE_DIR)
	rm -rf $(SRC_PACKAGE_DIR)/vendor/SDL/build $(SRC_PACKAGE_DIR)/vendor/SDL/install
	cp main.cpp koncepcja.cfg.tmpl koncepcja.cfg makefile README.md INSTALL.md LICENSE.md NOTICE.md .release-please-manifest.json $(SRC_PACKAGE_DIR)
	# debian/rules patches the vendored SDL3 with this one.
	mkdir -p $(SRC_PACKAGE_DIR)/scripts && cp scripts/apply-sdl-patches.cmake $(SRC_PACKAGE_DIR)/scripts/
	# `make install` stages through these two.
	mkdir -p $(SRC_PACKAGE_DIR)/tools && cp tools/stage_runtime_files.sh tools/runtime_files.txt $(SRC_PACKAGE_DIR)/tools/
	mkdir -p $(SRC_PACKAGE_DIR)/docs && cp docs/ipc-protocol.md $(SRC_PACKAGE_DIR)/docs/
	tar jcf $(SRC_PACKAGE_DIR).tar.bz2 -C $(ARCHIVE_DIR) koncepcja-$(VERSION)
	ln -s koncepcja-$(VERSION).tar.bz2 $(ARCHIVE_DIR)/koncepcja_$(VERSION).orig.tar.bz2 || true

endif  # ARCH =? macos

# Where the installed config points for resources/cart/snap. Defaults to the
# staged location so `make install DESTDIR=… && test_make_install.sh` runs the
# staged tree in place; a package build passes the final path
# (SHARE_PATH=/usr/share/koncepcja) so DESTDIR is not baked into /etc.
SHARE_PATH ?= $(DESTDIR)$(prefix)/share/koncepcja

install: $(TARGET)
	install -D $(TARGET) $(DESTDIR)$(prefix)/bin/$(TARGET)
	install -D -m644 resources/freedesktop/koncepcja.desktop $(DESTDIR)$(prefix)/share/applications/koncepcja.desktop
	# Square icons rendered from the .icns master (resources/freedesktop/icons):
	# the hicolor theme for desktops, share/pixmaps for anything older.
	for d in resources/freedesktop/icons/hicolor/*/apps; do \
		size=$$(basename $$(dirname $$d)); \
		install -D -m644 $$d/koncepcja.png $(DESTDIR)$(prefix)/share/icons/hicolor/$$size/apps/koncepcja.png; \
	done
	install -D -m644 resources/freedesktop/icons/hicolor/256x256/apps/koncepcja.png $(DESTDIR)$(prefix)/share/pixmaps/koncepcja.png
	install -D $(GROFF_DOC) $(DESTDIR)$(prefix)/share/man/man6/koncepcja.6
	if [ ! -f $(DESTDIR)/etc/koncepcja.cfg ]; then \
		install -D -m664 koncepcja.cfg.tmpl $(DESTDIR)/etc/koncepcja.cfg; \
		sed -i "s,__SHARE_PATH__,$(SHARE_PATH)," $(DESTDIR)/etc/koncepcja.cfg; \
		sed -i "s,__USER_PATH__,$(SHARE_PATH)," $(DESTDIR)/etc/koncepcja.cfg; \
	fi
	# Only what the program reads at run time; the menu entry and icons above
	# are the rest of what resources/ holds for Linux.
	tools/stage_runtime_files.sh $(DESTDIR)$(prefix)/share/koncepcja

endif

####################################
### Tests
####################################

googletest:
	@[ -d googletest ] || git clone https://github.com/google/googletest.git

TEST_CFLAGS = $(COMMON_CFLAGS) $(MACOS_MIN_FLAG) -I$(GTEST_DIR)/include -I$(GTEST_DIR) -I$(GMOCK_DIR)/include -I$(GMOCK_DIR)
# Absolute source-tree path, so version_source_test can find the manifest no
# matter what directory the runner is launched from.  TEST-ONLY on purpose: as a
# COMMON_CFLAGS define it baked the build machine's path into every shipped
# object.  Single-quoted so a checkout path containing spaces still builds.
TEST_CFLAGS += '-DKONCPC_SOURCE_DIR="$(CURDIR)"'
# Clang accepts C++20 designated initializers under -std=c++17 as an extension;
# MSVC /std:c++17 rejects them (C7555). Make them an error here so Linux/macOS
# catch it before MSVC CI. GCC has no such flag; it only warns, and only under -pedantic.
ifneq ($(findstring clang,$(shell $(CXX) --version 2>/dev/null)),)
TEST_CFLAGS += -Werror=c++20-designator
endif
GTEST_DIR = googletest/googletest/
GMOCK_DIR = googletest/googlemock/

$(GTEST_DIR)/src/gtest-all.cc: googletest
$(GMOCK_DIR)/src/gmock-all.cc: googletest

$(TEST_DEPENDS): $(OBJDIR)/%.d: %.cpp googletest
	@echo Computing dependencies for $<
	@mkdir -p `dirname $@`
	@$(CXX) -MM $(call dep_flags,$(BUILD_FLAGS) $(TEST_CFLAGS)) $< | { sed 's#^[^:]*\.o[ :]*#$(OBJDIR)/$*.o $(OBJDIR)/$*.d : #g' ; echo "%.h:;" ; echo "" ; } > $@

$(TEST_OBJECTS): $(OBJDIR)/%.o: %.cpp googletest
	$(CXX) -c $(BUILD_FLAGS) $(TEST_CFLAGS) -o $@ $<

$(OBJDIR)/$(GTEST_DIR)/src/gtest-all.o: $(GTEST_DIR)/src/gtest-all.cc googletest
	@mkdir -p `dirname $@`
	$(CXX) -c $(BUILD_FLAGS) $(TEST_CFLAGS) -o $@ $<

$(OBJDIR)/$(GMOCK_DIR)/src/gmock-all.o: $(GMOCK_DIR)/src/gmock-all.cc googletest
	@mkdir -p `dirname $@`
	$(CXX) -c $(BUILD_FLAGS) $(TEST_CFLAGS) -o $@ $<

$(TEST_TARGET): $(OBJECTS) $(TEST_OBJECTS) $(OBJDIR)/$(GTEST_DIR)/src/gtest-all.o $(OBJDIR)/$(GMOCK_DIR)/src/gmock-all.o
	$(CXX) $(LDFLAGS) -o $(TEST_TARGET) $(OBJDIR)/$(GTEST_DIR)/src/gtest-all.o $(OBJDIR)/$(GMOCK_DIR)/src/gmock-all.o $(TEST_OBJECTS) $(OBJECTS) $(LIBS) -lpthread
	@mkdir -p obj && printf '%s' '$(BUILD_CONFIG)' > $(TEST_TARGET_CONFIG)

# --- Standalone chip-simulation host --------------------------------------------
# Runs the src/hw simulation cores (Z80/GA/CRTC/PPI/PSG/memory/video) as a live CPC in
# an SDL window. Self-contained: only the hw Devices + SDL, NOT the legacy loop, so the
# per-chip simulations stay swappable and independently verifiable.
SIM_TARGET = koncepcja_sim
SIM_HW_SRCS = $(wildcard src/hw/*.cpp) $(wildcard src/subcycle/*.cpp) \
              src/recording_file.cpp src/startup_manifest.cpp
sim: sim/koncepcja_sim.cpp $(SIM_HW_SRCS)
	$(CXX) -std=c++17 -O2 -Isrc $(PKG_SDL_CFLAGS) -o $(SIM_TARGET) $^ $(PKG_SDL_LIBS) $(LDFLAGS)

# Headless build (no SDL): batch --frames/--shot only, for CI / smoke tests.
sim_headless: sim/koncepcja_sim.cpp $(SIM_HW_SRCS)
	$(CXX) -std=c++17 -O2 -Isrc -DSIM_HEADLESS_ONLY -o $(SIM_TARGET)_headless $^

# CPCT bus tap rig (no SDL): boot a given lower ROM with the tap attached and
# write the trace (+ per-frame framebuffer PPMs with --dump-frames); the other
# side of the comparison is the CoPyCat RTL bench. See docs/cpct-tap.md.
cpct_tap_rig: sim/cpct_tap_rig.cpp $(SIM_HW_SRCS)
	$(CXX) -std=c++17 -O2 -Isrc -o cpct_tap_rig $^

# PSG oracle rig (no SDL): the PSG Device driven by a scripted register
# program through the AY bus, generators dumped per PSG clock (copycat/sim/psg).
psg_oracle_rig: sim/psg_oracle_rig.cpp $(SIM_HW_SRCS)
	$(CXX) -std=c++17 -O2 -Isrc -o psg_oracle_rig $^

# --- Board-only CI gate (beads-cv2.3) -------------------------------------------
# The sub-cycle board (src/hw + src/subcycle) must link without the host runtime:
# no SDL, no ImGui, no app globals. Nothing else builds these targets, so this is
# the gate that keeps the property from rotting (sim/ had already stopped
# compiling unnoticed). `sim` is here too: it is the SDL host the sim sources
# share, and only the headless half is otherwise compiled. The smoke boots 100
# frames and fails on a blank framebuffer; bench then runs a short fixed trace.
BOARD_SMOKE_FRAMES ?= 100
board_only: sim sim_headless cpct_tap_rig psg_oracle_rig
	./$(SIM_TARGET)_headless --frames $(BOARD_SMOKE_FRAMES) 2>&1 | tee /dev/stderr | \
	  grep -Eq 'ran $(BOARD_SMOKE_FRAMES) frames, [1-9][0-9]*/'
	$(MAKE) bench PGO_BENCH_FRAMES=$(BOARD_SMOKE_FRAMES)

# tools/fb_dump: copies the latest frame out of a running core's frame ring
# into a PNG or PPM (beads-0ir.3, docs/protocol/fb-ring-v1.md). Plain C with
# no header of the emulator; the KCPC suite of e2e_test runs it.
ifeq ($(PLATFORM),windows)
FB_DUMP = fb_dump.exe
else
FB_DUMP = fb_dump
endif
# shm_open lives in librt before glibc 2.34.
ifeq ($(ARCH),linux)
FB_DUMP_LIBS = -lrt
endif
$(FB_DUMP): tools/fb_dump.c
	$(CC) -std=c11 -O2 -Wall -Wextra $(MACOS_MIN_FLAG) -o $@ $< $(FB_DUMP_LIBS)
.PHONY: fb_dump_tool
fb_dump_tool: $(FB_DUMP)

# --- FPS benchmark + PGO 2-phase flow (beads-lcfa / plan §10-B4, risk #5) -------
# A FIXED, deterministic headless cold-boot trace (sim/bench_fps.cpp) reusing the
# sim source set (hw Devices + subcycle) — no SDL, no legacy loop — so the FPS is
# the engine that actually ships. It is both the PGO training workload AND the
# thing measured. Dispatch path is a BUILD property, not a runtime flag:
#   make bench          → pluggable board_tick (the shipping DEFAULT path)
#   make bench SOLDERED=1→ tick_soldered (measurement-only direct dispatch)
# `make pgo` runs the full instrument -> train -> merge -> optimise flow and
# prints the FPS; add SOLDERED=1 for the monomorphic ceiling that quoted "114".
#
# LTO/PGO here are clang/llvm on macos+linux ONLY and are NEVER applied to the
# MINGW toolchain: the pgo target hard-errors for win32/win64, and BENCH_OPT is
# expanded only inside these opt-in recipes, never in the default/distrib build.
BENCH_TARGET = koncepcja_bench
BENCH_SRCS = sim/bench_fps.cpp $(SIM_HW_SRCS)
# Release-tier optimisation, mirroring RELEASE_FLAGS' core (LTO on macos as in the
# shipping build). SOLDERED=1 compiles the direct-dispatch measurement path.
BENCH_OPT = -O2 -funroll-loops -ffast-math -fomit-frame-pointer -finline-functions
ifeq ($(ARCH),macos)
BENCH_OPT += -flto
endif
ifdef SOLDERED
BENCH_OPT += -DSOLDERED
endif

bench: $(BENCH_SRCS)
	$(CXX) -std=c++17 $(BENCH_OPT) -Isrc -o $(BENCH_TARGET) $^
	./$(BENCH_TARGET) --frames $(PGO_BENCH_FRAMES)

# PGO artefacts (git-ignored; regenerated by `make pgo`) and trace lengths.
PGO_PROFRAW = $(BENCH_TARGET).profraw
PGO_PROFDATA = $(BENCH_TARGET).profdata
PGO_TRAIN_FRAMES ?= 1500
PGO_BENCH_FRAMES ?= 2000
# Train and measure the SHIPPING dispatch: the wake tier with every predicate
# armed (Gate B6; 0x3FF = all ten bits, see machine.cpp KONCPC_WAKE). PGO_WAKE=0
# keeps the wake dispatcher but forces every device awake per cycle (the bisect
# baseline).
PGO_WAKE ?= 0x3FF

ifeq ($(filter $(ARCH),macos linux),)
pgo:
	@echo "make pgo: profile-guided build is clang/llvm (macos/linux) only; ARCH=$(ARCH) is unsupported." && false
else
ifeq ($(ARCH),macos)
LLVM_PROFDATA ?= xcrun llvm-profdata
else
LLVM_PROFDATA ?= llvm-profdata
endif
# bench returns from main normally (no _exit), so LLVM's atexit writer flushes
# the counters — a plain profraw name suffices (the koncepcja binary needs %c
# only because cleanExit() calls _exit(); see the RELEASE_FLAGS note above).
pgo: $(BENCH_SRCS)
	@echo "==> PGO 1/3: instrument ($(if $(SOLDERED),soldered,pluggable) dispatch)"
	$(CXX) -std=c++17 $(BENCH_OPT) -fprofile-instr-generate -Isrc -o $(BENCH_TARGET)_gen $(BENCH_SRCS)
	@echo "==> PGO 2/3: train on the fixed headless traces ($(PGO_TRAIN_FRAMES) frames, 6128 + Plus, wake + fast tiers)"
	LLVM_PROFILE_FILE="$(PGO_PROFRAW)" KONCPC_WAKE=$(PGO_WAKE) ./$(BENCH_TARGET)_gen --frames $(PGO_TRAIN_FRAMES) --quiet
	LLVM_PROFILE_FILE="$(PGO_PROFRAW).plus" KONCPC_WAKE=$(PGO_WAKE) ./$(BENCH_TARGET)_gen --cpr rom/system.cpr --frames $(PGO_TRAIN_FRAMES) --quiet
	LLVM_PROFILE_FILE="$(PGO_PROFRAW).fast" KONCPC_TIER=fast ./$(BENCH_TARGET)_gen --frames $(PGO_TRAIN_FRAMES) --quiet
	LLVM_PROFILE_FILE="$(PGO_PROFRAW).fastplus" KONCPC_TIER=fast ./$(BENCH_TARGET)_gen --cpr rom/system.cpr --frames $(PGO_TRAIN_FRAMES) --quiet
	$(LLVM_PROFDATA) merge -o $(PGO_PROFDATA) $(PGO_PROFRAW) $(PGO_PROFRAW).plus $(PGO_PROFRAW).fast $(PGO_PROFRAW).fastplus
	@echo "==> PGO 3/3: rebuild optimised with the profile, then measure"
	$(CXX) -std=c++17 $(BENCH_OPT) -fprofile-instr-use=$(PGO_PROFDATA) -Wno-error=profile-instr-out-of-date -Wno-error=profile-instr-unprofiled -Isrc -o $(BENCH_TARGET) $(BENCH_SRCS)
	KONCPC_WAKE=$(PGO_WAKE) ./$(BENCH_TARGET) --frames $(PGO_BENCH_FRAMES)
endif

ifeq ($(PLATFORM),windows)
unit_test: $(TEST_TARGET) distrib
	cp $(TEST_TARGET) $(ARCHIVE_DIR)/
	rm -fr $(ARCHIVE_DIR)/test
	ln -s -f ../../test $(ARCHIVE_DIR)/test
	cd $(ARCHIVE_DIR) && ./$(TEST_TARGET) --gtest_shuffle

e2e_test: $(TARGET) $(FB_DUMP)
	cd test/integrated && ./run_tests.sh
else
unit_test: $(TEST_TARGET)
	./$(TEST_TARGET) --gtest_shuffle

e2e_test: $(TARGET) $(FB_DUMP)
	cd test/integrated && ./run_tests.sh

# The e2e suite as a slow CI runner sees it: on macOS pinned to the
# efficiency cores (taskpolicy -b), which is how timing-dependent harness
# flakes that only show up on shared CI Macs reproduce locally.
ifeq ($(ARCH),macos)
E2E_SLOW = taskpolicy -b
else
E2E_SLOW = nice -n 19
endif
e2e_test_slow: $(TARGET) $(FB_DUMP)
	cd test/integrated && $(E2E_SLOW) ./run_tests.sh
endif

BUNDLE_DIR=release/koncepcja-macos-bundle/konCePCja.app
# The appcast address, read from its one definition (update::kFeedUrl in
# src/update_core.h) so Sparkle's SUFeedURL and the Windows/Linux checker
# cannot drift apart. UpdateCore.FeedUrlIsOnOneLineTheMakefileCanRead keeps
# that line in the shape this sed expects.
UPDATE_FEED_URL := $(shell sed -n 's/^inline constexpr const char\* kFeedUrl = "\([^"]*\)";$$/\1/p' src/update_core.h)

macos_bundle: all
	rm -rf $(BUNDLE_DIR)
	mkdir -p $(BUNDLE_DIR)/Contents/MacOS
	mkdir -p $(BUNDLE_DIR)/Contents/Resources
	install $(TARGET) $(BUNDLE_DIR)/Contents/MacOS/$(TARGET)
	install resources/Info.plist $(BUNDLE_DIR)/Contents/
	# The version Sparkle compares against the feed's, and the oldest macOS
	# the binary starts on (its LC_BUILD_VERSION minos; the feed's
	# --min-macos says the same).
	plutil -replace CFBundleShortVersionString -string "$(KONCPC_VERSION)" $(BUNDLE_DIR)/Contents/Info.plist
	plutil -replace CFBundleVersion -string "$(KONCPC_VERSION)" $(BUNDLE_DIR)/Contents/Info.plist
	minos=$$(vtool -show-build $(TARGET) | awk '$$1 == "minos" { print $$2; exit }'); \
	  [ -n "$$minos" ] || { echo "no minos in $(TARGET)'s LC_BUILD_VERSION" >&2; exit 1; }; \
	  plutil -replace LSMinimumSystemVersion -string "$$minos" $(BUNDLE_DIR)/Contents/Info.plist
	install -m664 koncepcja.cfg.tmpl $(BUNDLE_DIR)/Contents/Resources/koncepcja.cfg
	# Shipped content stays in the bundle; the user's own files go to the
	# pref path, since every update replaces the bundle (config_location.h).
	gsed -i -e "s,__SHARE_PATH__,../Resources," -e "s,__USER_PATH__,~/Library/Application Support/konCePCja/konCePCja," $(BUNDLE_DIR)/Contents/Resources/koncepcja.cfg
	# The bundle's icon, where Info.plist's CFBundleIconFile looks for it.
	install -m644 resources/koncepcja.icns $(BUNDLE_DIR)/Contents/Resources/
	cp -r licenses $(BUNDLE_DIR)/Contents/Resources
	tools/stage_runtime_files.sh $(BUNDLE_DIR)/Contents/Resources macos
	cp LICENSE.md NOTICE.md README.md $(BUNDLE_DIR)/Contents/Resources/
	mkdir -p $(BUNDLE_DIR)/Contents/Resources/docs && cp docs/ipc-protocol.md $(BUNDLE_DIR)/Contents/Resources/docs/
	mkdir -p $(BUNDLE_DIR)/Contents/Frameworks
	# Bring in every library the executable loads, and every library those
	# load, and point all of them inside the bundle (beads-9ejk). SDL3 is named
	# as @rpath/..., so say where it is.
	tools/macos_bundle_libs.sh $(BUNDLE_DIR) $(TARGET) $(SDL_VENDOR_BUILD)/lib
ifeq ($(HAVE_SPARKLE),1)
	# Sparkle, with the feed, its public key and a weekly backstop for its
	# own timer (the day schedule in updater_sparkle.mm does the checking).
	# SUEnableAutomaticChecks stays unset: Sparkle asks on the second launch.
	[ -n "$(SPARKLE_PUBLIC_KEY)" ] || { echo "a release bundle needs SPARKLE_PUBLIC_KEY (the EdDSA public key)" >&2; exit 1; }
	[ -n "$(UPDATE_FEED_URL)" ] || { echo "could not read update::kFeedUrl from src/update_core.h" >&2; exit 1; }
	ditto $(SPARKLE_DIR)/Sparkle.framework $(BUNDLE_DIR)/Contents/Frameworks/Sparkle.framework
	plutil -replace SUFeedURL -string "$(UPDATE_FEED_URL)" $(BUNDLE_DIR)/Contents/Info.plist
	plutil -replace SUPublicEDKey -string "$(SPARKLE_PUBLIC_KEY)" $(BUNDLE_DIR)/Contents/Info.plist
	plutil -replace SUScheduledCheckInterval -integer 604800 $(BUNDLE_DIR)/Contents/Info.plist
endif
	# Sign inside out, without --deep (Developer ID if the keychain has one,
	# otherwise ad-hoc).
	tools/macos_sign_bundle.sh $(BUNDLE_DIR)
	# After signing, so the check sees what ships.
	tools/macos_bundle_libs.sh --check $(BUNDLE_DIR) $(TARGET)
	codesign --verify --deep --strict $(BUNDLE_DIR)
	tools/make_dmg.sh $(BUNDLE_DIR) release/koncepcja-macos-bundle/konCePCja.dmg konCePCja-$(VERSION)

clang-tidy:
	if $(CLANG_TIDY) $(FORMAT_SOURCES) -header-filter=src/* -- $(COMMON_CFLAGS) | grep "."; then false; fi
	./tools/check_includes.sh

# clang-tidy over the files a change touches only, failing on a finding that is
# not already at BASE (beads-myd6).  The whole-tree target above fails on any
# finding anywhere, and the files other branches have open still carry some
# (beads-44jk), so CI keeps it informational.  This is the gate CI runs on a
# pull request.
BASE ?= origin/master
clang-tidy-changed:
	CLANG_TIDY="$(CLANG_TIDY)" ./tools/clang_tidy_changed.sh --base $(BASE) \
		-- $(COMMON_CFLAGS)

clang-format:
	./tools/check_clang_format.sh $(CLANG_FORMAT) "-style=Google" $(FORMAT_SOURCES) $(TEST_SOURCES) $(FORMAT_HEADERS) $(TEST_HEADERS)

fix-clang-format:
	$(CLANG_FORMAT) -style=Google -i $(FORMAT_SOURCES) $(TEST_SOURCES) $(FORMAT_HEADERS) $(TEST_HEADERS)

doxygen:
	doxygen doxygen.cfg

####################################
### Coverage targets
####################################

coverage: clean
	$(MAKE) COVERAGE=1 unit_test
	$(MAKE) coverage-report

# Prefer xcrun-wrapped LLVM tools (Xcode), fall back to bare commands
ifeq ($(UNAME_S),Darwin)
  LLVM_PROFDATA := $(shell command -v xcrun >/dev/null 2>&1 && echo "xcrun llvm-profdata" || echo "llvm-profdata")
  LLVM_COV := $(shell command -v xcrun >/dev/null 2>&1 && echo "xcrun llvm-cov" || echo "llvm-cov")
endif

coverage-report:
ifeq ($(UNAME_S),Darwin)
	@mkdir -p coverage
	LLVM_PROFILE_FILE="coverage-%p.profraw" ./$(TEST_TARGET) --gtest_shuffle || true
	$(LLVM_PROFDATA) merge -sparse coverage-*.profraw -o coverage.profdata
	$(LLVM_COV) show ./$(TEST_TARGET) -instr-profile=coverage.profdata -format=html -output-dir=coverage/html src/
	$(LLVM_COV) report ./$(TEST_TARGET) -instr-profile=coverage.profdata src/
	@echo "Coverage report: coverage/html/index.html"
else
	@mkdir -p coverage
	lcov --directory obj/ --capture --output-file coverage/coverage.info \
		--exclude '/usr/include/*' \
		--exclude '*/googletest/*' \
		--exclude '*/vendor/*' \
		--exclude '*/test/*' || true
	genhtml coverage/coverage.info --output-directory coverage/html --demangle-cpp || true
	gcovr --root . --filter='src/.*' --exclude='vendor/.*' --exclude='googletest/.*' --exclude='test/.*' \
		--html coverage/gcovr.html --json coverage/coverage.json --print-summary || true
	@echo "Coverage reports:"
	@echo "  HTML: coverage/html/index.html"
	@echo "  GCovr: coverage/gcovr.html"
	@echo "  JSON: coverage/coverage.json"
endif

coverage-clean:
	rm -rf coverage/ coverage-*.profraw coverage.profdata coverage.info
	find obj/ -name "*.gcda" -exec rm -f {} + 2>/dev/null || true
	find obj/ -name "*.gcno" -exec rm -f {} + 2>/dev/null || true

clean:
	rm -rf obj/ release/ .pc/ doxygen/
	rm -f test_runner test_runner.exe koncepcja koncepcja.exe .debug tags
	rm -f fb_dump fb_dump.exe
	rm -f koncepcja_sim koncepcja_sim_headless koncepcja_bench koncepcja_bench_gen
	rm -f cpct_tap_rig psg_oracle_rig
	rm -f koncepcja_bench.profraw koncepcja_bench.profdata

-include $(DEPENDS) $(MM_DEPENDS) $(IMGUI_DEPENDS) $(TEST_DEPENDS)
