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

.PHONY: all cia clean assets

all: $(TARGET).3dsx

assets:
> bannertool makesmdh -s "AuraPlayer Pro" -l "High-Res MP3 & WAV Audio Player" -p "Custom Homebrew" -i icon.png -o icon.icn
> bannertool makebanner -i banner.png -a jingle.wav -o banner.bnr

cia: $(TARGET).elf assets
> makerom -f cia -o $(TARGET).cia -elf $(TARGET).elf -rsf app.rsf -icon icon.icn -banner banner.bnr -target t

$(TARGET).3dsx: $(TARGET).elf assets
> 3dsxtool $< $@ --smdh=icon.icn

$(TARGET).elf: $(OFILES)
> $(LD) $(LDFLAGS) $(OFILES) $(LIBS) -o $@

%.o: $(SOURCES)/%.c
> $(CC) $(CFLAGS) -c $< -o $@

clean:
> rm -f *.o *.elf *.3dsx *.cia *.map *.icn *.bnr
