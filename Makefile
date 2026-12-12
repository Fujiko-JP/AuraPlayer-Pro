.RECIPEPREFIX := >
TARGET := 3DS_AuraPlayer
SOURCES := source

ARCH := -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft
CFLAGS := -g -Wall -O2 -mword-relocations -fomit-frame-pointer -ffunction-sections $(ARCH) -D__3DS__ -I$(DEVKITPRO)/libctru/include -I$(DEVKITPRO)/portlibs/3ds/include -Isource
LDFLAGS := -specs=3dsx.specs -g $(ARCH) -Wl,-Map,$(TARGET).map -L$(DEVKITPRO)/libctru/lib -L$(DEVKITPRO)/portlibs/3ds/lib
LIBS := -lcitro2d -lcitro3d -lctru -lm

CC := arm-none-eabi-gcc
LD := arm-none-eabi-gcc

CFILES := $(wildcard $(SOURCES)/*.c)
OFILES := $(notdir $(CFILES:.c=.o))

.PHONY: all clean

all: $(TARGET).3dsx

$(TARGET).3dsx: $(TARGET).elf
> 3dsxtool $< $@ --smdh=icon.icn

$(TARGET).elf: $(OFILES)
> $(LD) $(LDFLAGS) $(OFILES) $(LIBS) -o $@

%.o: $(SOURCES)/%.c
> $(CC) $(CFLAGS) -c $< -o $@

clean:
> rm -f *.o *.elf *.3dsx *.cia *.map *.icn
