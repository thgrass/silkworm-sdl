CC      = gcc
CFLAGS  = -O2 -Wall -Wno-unused -I. -Imusashi $(shell sdl2-config --cflags)
LDFLAGS = $(shell sdl2-config --libs) -lm

MUSASHI = musashi/m68kcpu.c musashi/m68kops.c musashi/softfloat/softfloat.c
MUSASHI_DEFS = -DM68K_EMULATE_010=0 -DM68K_EMULATE_EC020=0 -DM68K_EMULATE_020=0 \
               -DM68K_EMULATE_030=0 -DM68K_EMULATE_040=0

OBJS = main.o pm_hw.o pm_render.o pm_audio.o musashi_wrap.o m68kcpu.o m68kops.o softfloat.o

silkworm: $(OBJS)
	$(CC) -o $@ $(OBJS) $(LDFLAGS)

main.o: main.c pm_hw.h pm_render.h pm_audio.h
	$(CC) $(CFLAGS) -c main.c
pm_hw.o: pm_hw.c pm_hw.h
	$(CC) $(CFLAGS) -c pm_hw.c
pm_audio.o: pm_audio.c pm_audio.h pm_hw.h
	$(CC) $(CFLAGS) -c pm_audio.c
pm_render.o: pm_render.c pm_render.h pm_hw.h
	$(CC) $(CFLAGS) -c pm_render.c
musashi_wrap.o: musashi_wrap.c
	$(CC) $(CFLAGS) $(MUSASHI_DEFS) -c musashi_wrap.c
m68kcpu.o: musashi/m68kcpu.c
	$(CC) $(CFLAGS) $(MUSASHI_DEFS) -c musashi/m68kcpu.c
m68kops.o: musashi/m68kops.c
	$(CC) $(CFLAGS) $(MUSASHI_DEFS) -c musashi/m68kops.c
softfloat.o: musashi/softfloat/softfloat.c
	$(CC) $(CFLAGS) $(MUSASHI_DEFS) -c musashi/softfloat/softfloat.c

clean:
	rm -f *.o silkworm
.PHONY: clean
