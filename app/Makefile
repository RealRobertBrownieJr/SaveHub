#---------------------------------------------------------------------------------
# SaveHub - community save library for Switch 2 (libounce / kaiHEN NRO)
#---------------------------------------------------------------------------------
.SUFFIXES:

ifeq ($(strip $(DEVKITPRO)),)
$(error "Please set DEVKITPRO in your environment. export DEVKITPRO=<path to>/devkitPro")
endif

TOPDIR ?= $(CURDIR)

# Build for Switch 2 by default (libounce). Use PLATFORM=switch1 with standard
# libnx to produce a Switch 1 compatible NRO (build_switch1.ps1).
PLATFORM ?= switch2
ifeq ($(PLATFORM),switch1)
include $(DEVKITPRO)/libnx/switch_rules
LIBNX		:=	$(DEVKITPRO)/libnx
TARGET		:=	savehub_switch1
BUILD		:=	build_switch1
ARCH		:=	-march=armv8-a+crc+crypto -mtp=soft -fPIE
PLAT_DEFS	:=	-D__SWITCH__
LIBS		:=	-lminizip -lz -lnx
LIBDIRS		:=	$(PORTLIBS) $(LIBNX)
else
include $(DEVKITPRO)/libounce/switch2_rules
TARGET		:=	savehub
BUILD		:=	build
ARCH		:=	$(SWITCH2_CPU) -mtp=soft -fPIE
PLAT_DEFS	:=	-D__SWITCH__ -D__SWITCH2__
LIBS		:=	-lminizip -lz -lnx
LIBDIRS		:=	$(PORTLIBS) $(PORTLIBS_SWITCH2) $(LIBNX)
endif

SOURCES		:=	source
DATA		:=	data
INCLUDES	:=	include
ROMFS		:=	romfs

APP_TITLE	:=	SaveHub
APP_AUTHOR	:=	RobertBrownieJr
APP_VERSION	:=	0.1.5
APP_TITLEID	:=	0100000000005348
APP_ICON	:=	$(CURDIR)/icon.jpg

CFLAGS	:=	-g -Wall -O2 -ffunction-sections -fdata-sections -ffile-prefix-map=$(TOPDIR)=. \
			$(ARCH) $(DEFINES)

CFLAGS	+=	$(INCLUDE) $(PLAT_DEFS)

CXXFLAGS	:=	$(CFLAGS) -fno-rtti -fno-exceptions

ASFLAGS	:=	-g $(ARCH)
LDFLAGS	=	-specs=$(LIBNX)/switch.specs -g $(ARCH) -Wl,-Map,$(notdir $*.map)

#---------------------------------------------------------------------------------
ifneq ($(BUILD),$(notdir $(CURDIR)))

export OUTPUT	:=	$(CURDIR)/$(TARGET)
export TOPDIR	:=	$(CURDIR)

export VPATH	:=	$(foreach dir,$(SOURCES),$(CURDIR)/$(dir)) \
			$(foreach dir,$(DATA),$(CURDIR)/$(dir))

export DEPSDIR	:=	$(CURDIR)/$(BUILD)

CFILES		:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.c)))
CPPFILES	:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.cpp)))
SFILES		:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.s)))
BINFILES	:=	$(foreach dir,$(DATA),$(notdir $(wildcard $(dir)/*.*)))

ifeq ($(strip $(CPPFILES)),)
	export LD	:=	$(CC)
else
	export LD	:=	$(CXX)
endif

export OFILES_BIN	:=	$(addsuffix .o,$(BINFILES))
export OFILES_SRC	:=	$(CPPFILES:.cpp=.o) $(CFILES:.c=.o) $(SFILES:.s=.o)
export OFILES		:=	$(OFILES_BIN) $(OFILES_SRC)
export HFILES_BIN	:=	$(addsuffix .h,$(subst .,_,$(BINFILES)))

export INCLUDE	:=	$(foreach dir,$(INCLUDES),-I$(CURDIR)/$(dir)) \
			$(foreach dir,$(LIBDIRS),-I$(dir)/include) \
			-I$(CURDIR)/$(BUILD)

export LIBPATHS	:=	$(foreach dir,$(LIBDIRS),-L$(dir)/lib)

ifeq ($(strip $(NO_ICON)),)
	export NROFLAGS += --icon=$(APP_ICON)
endif

ifeq ($(strip $(NO_NACP)),)
	export NROFLAGS += --nacp=$(CURDIR)/$(TARGET).nacp
endif

APP_ROMFS := $(CURDIR)/romfs
export NROFLAGS += --romfsdir=$(APP_ROMFS)

ifneq ($(APP_TITLEID),)
	export NACPFLAGS += --titleid=$(APP_TITLEID)
endif

.PHONY: $(BUILD) clean all

all: $(BUILD)

$(BUILD):
	@[ -d $@ ] || mkdir -p $@
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

clean:
	@echo clean ...
	@rm -fr $(BUILD) $(TARGET).nro $(TARGET).nacp $(TARGET).elf

#---------------------------------------------------------------------------------
else
.PHONY:	all

DEPENDS	:=	$(OFILES:.o=.d)

all	:	$(OUTPUT).nro

$(OUTPUT).nro	:	$(OUTPUT).elf $(OUTPUT).nacp

$(OUTPUT).elf	:	$(OFILES)

$(OFILES_SRC)	: $(HFILES_BIN)

%.bin.o	%_bin.h :	%.bin
	@echo $(notdir $<)
	@$(bin2o)

-include $(DEPENDS)

endif
#---------------------------------------------------------------------------------
