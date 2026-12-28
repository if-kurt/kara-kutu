# kk-kabuk derleme: LVGL v9.2.2 kaynaklari dogrudan derlenir (cmake/python yok).
# Cihaz:  make -j3            -> build-a64/kk-kabuk (aarch64, strip'li)
# Masa:   make -j3 HOST=1     -> build-host/kk-kabuk (x86_64, sinama icin)
LVGL    := lvgl
ifeq ($(HOST),1)
CC      := gcc
STRIP   := strip
B       := build-host
else
CC      := aarch64-linux-gnu-gcc
STRIP   := aarch64-linux-gnu-strip
B       := build-a64
endif

COMMON  := -O2 -std=gnu17 -ffunction-sections -fdata-sections -fno-strict-aliasing \
           -DLV_CONF_INCLUDE_SIMPLE -DLV_LVGL_H_INCLUDE_SIMPLE -I. -I$(LVGL) -I$(LVGL)/src
LDFLAGS := -Wl,--as-needed -Wl,-z,max-page-size=4096 -Wl,--gc-sections -Wl,-z,relro,-z,now
LIBS    := -lm

# Cizim/surucu dizinlerinden yalniz yazilim yolu; asm (.S) ve donanim cizicileri derlenmez.
LVDIRS  := core display draw font indev layouts misc osal stdlib themes tick widgets libs/tiny_ttf libs/bin_decoder libs/qrcode
EXCL    := -not -path '*/nxp/*' -not -path '*/renesas/*' -not -path '*/sdl/*' -not -path '*/vg_lite/*' \
           -not -path '*/arm2d/*' -not -path '*/espressif/*' -not -path '*/opengles/*' -not -path '*/stdlib/rtthread/*' \
           -not -path '*/stdlib/micropython/*' -not -path '*/osal/*' -not -path '*/stdlib/builtin/*'
LVSRC   := $(LVGL)/src/lv_init.c $(LVGL)/src/osal/lv_os_none.c $(LVGL)/src/osal/lv_os.c \
           $(shell find $(addprefix $(LVGL)/src/,$(LVDIRS)) -name '*.c' $(EXCL) | sort)
LVOBJ   := $(patsubst $(LVGL)/%.c,$(B)/lv/%.o,$(LVSRC))

all: $(B)/kk-kabuk
	@ls -l $(B)/kk-kabuk

$(B)/lv/%.o: $(LVGL)/%.c lv_conf.h
	@mkdir -p $(dir $@)
	@$(CC) $(COMMON) -w -c $< -o $@

$(B)/kk-kabuk.o: src/kk-kabuk.c lv_conf.h
	@mkdir -p $(B)
	$(CC) $(COMMON) -Wall -Wextra -Wno-unused-parameter -c $< -o $@

# Yazi tipi: DejaVu Sans (serbest lisans), C dizisi olarak gomulur.
$(B)/yazi_ttf.c: yazi/yazi.ttf
	@mkdir -p $(B)
	cd yazi && xxd -i yazi.ttf | sed 's/^unsigned char/const unsigned char/; s/^unsigned int/const unsigned int/' > ../$@

$(B)/yazi_ttf.o: $(B)/yazi_ttf.c
	$(CC) -O2 -c $< -o $@

# Kalin yazi tipi: DejaVu Sans Bold (ayni lisans).
$(B)/kalin_ttf.c: yazi/kalin.ttf
	@mkdir -p $(B)
	cd yazi && xxd -i kalin.ttf | sed 's/^unsigned char/const unsigned char/; s/^unsigned int/const unsigned int/' > ../$@

$(B)/kalin_ttf.o: $(B)/kalin_ttf.c
	$(CC) -O2 -c $< -o $@

$(B)/kk-kabuk.o: src/parlak_tablo.h

$(B)/kk-kabuk.unstripped: $(B)/kk-kabuk.o $(B)/yazi_ttf.o $(B)/kalin_ttf.o $(LVOBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LIBS)

$(B)/kk-kabuk: $(B)/kk-kabuk.unstripped
	$(STRIP) -o $@ $<

clean:
	rm -rf build-a64 build-host

.PHONY: all clean
