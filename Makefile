.SUFFIXES:

ifeq ($(strip $(DEVKITPRO)),)
$(error "Please set DEVKITPRO in your environment. export DEVKITPRO=/opt/devkitpro")
endif

TOPDIR ?= $(CURDIR)

#-------------------------------------------------------------------------------
# App metadata (must come before wut_rules so WUHB_OPTIONS is built correctly)
#-------------------------------------------------------------------------------
TARGET        := soundcloud-wiiu
BUILD         := build
DATA          :=

APP_NAME       := SoundU
APP_SHORTNAME  := SoundU
APP_AUTHOR     := WiiU Homebrew
APP_CONTENT    := $(TOPDIR)/content
APP_ICON       := $(TOPDIR)/meta/icon.png
APP_TV_SPLASH  := $(TOPDIR)/meta/tv-splash.png
APP_DRC_SPLASH := $(TOPDIR)/meta/drc-splash.png

include $(DEVKITPRO)/wut/share/wut_rules

#-------------------------------------------------------------------------------
# Sources: only the native SoundCloud beta (no unused Spotify UI/audio code)
#-------------------------------------------------------------------------------
SOURCES := src               \
           src/soundcloud    \
           vendor/cJSON     \
           vendor/faad

INCLUDES := src vendor vendor/faad

#-------------------------------------------------------------------------------
# Build flags
#-------------------------------------------------------------------------------
CFLAGS   := -g -Wall -Wextra -O2 $(MACHDEP)     \
            -Wno-unused-parameter                 \
            -Wno-missing-field-initializers       \
            -Wno-implicit-fallthrough             \
            -Wno-maybe-uninitialized -DPACKAGE_VERSION=\"2.11.2\" -DHAVE_STDINT_H=1 -DHAVE_STRING_H=1

CXXFLAGS := $(CFLAGS) -std=c++17 -fexceptions -fno-rtti

ASFLAGS  := $(ARCH)
LDFLAGS   = $(ARCH) $(RPXSPECS) -Wl,-Map,$(notdir $*.map)

LIBS     := -lSDL2_ttf      \
            -lharfbuzz      \
            -lfreetype      \
            -lpng16         \
            -lbz2           \
            -lSDL2          \
            -lcurl          \
            -lbrotlidec     \
            -lbrotlicommon  \
            -lmbedtls       \
            -lmbedcrypto    \
            -lmbedx509      \
            -lz             \
            -lwutd          \
            -lwut

LIBDIRS  := $(WUT_ROOT) $(PORTLIBS)

#-------------------------------------------------------------------------------
# Two-phase devkitPro build
#-------------------------------------------------------------------------------
ifneq ($(BUILD),$(notdir $(CURDIR)))

export OUTPUT  := $(CURDIR)/$(TARGET)
export TOPDIR  := $(CURDIR)
export DEPSDIR := $(CURDIR)/$(BUILD)

CFILES   := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(TOPDIR)/$(dir)/*.c)))
CPPFILES := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(TOPDIR)/$(dir)/*.cpp)))
SFILES   := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(TOPDIR)/$(dir)/*.s)))

export OFILES  := $(CPPFILES:.cpp=.o) $(CFILES:.c=.o) $(SFILES:.s=.o)

export INCLUDE := $(foreach dir,$(INCLUDES),-I$(TOPDIR)/$(dir)) \
                  $(foreach dir,$(LIBDIRS),-I$(dir)/include)    \
                  -I$(CURDIR)/$(BUILD)

export LIBPATHS := $(foreach dir,$(LIBDIRS),-L$(dir)/lib)

export VPATH := $(foreach dir,$(SOURCES),$(TOPDIR)/$(dir)) \
                $(foreach dir,$(DATA),$(TOPDIR)/$(dir))

.PHONY: $(BUILD) clean all

all: $(BUILD)

$(BUILD):
	@[ -d $@ ] || mkdir -p $@
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

clean:
	@echo clean ...
	@rm -rf $(BUILD) $(TARGET).elf $(TARGET).rpx $(TARGET).wuhb

else

CPPFLAGS := $(INCLUDE)
LD       := $(CXX)
DEPENDS  := $(OFILES:.o=.d)

$(OUTPUT).wuhb : $(OUTPUT).rpx
$(OUTPUT).rpx  : $(OUTPUT).elf
$(OUTPUT).elf  : $(OFILES)

-include $(DEPENDS)

endif
