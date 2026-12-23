#!/bin/bash
# Boot original IPF, save a TITLE-SCREEN state (no fire pressed) + a gameplay state.
IMG="${1:-/datadisk/Silkworm/sps-0388/Silkworm.ipf}"
FSUAE=/home/grass/Documents/FS-UAE/Linux/x86-64/fs-uae
KICK=/home/grass/Documents/FS-UAE/Kickstarts/amiga-os-130.rom
OUT=/datadisk/Silkworm/analysis
STATE_DIR=/tmp/silk-title
export DISPLAY=:0 LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe __GLX_VENDOR_LIBRARY_NAME=mesa
mkdir -p "$OUT" "$STATE_DIR"; rm -f "$STATE_DIR"/* 2>/dev/null
pkill -f 'Linux/x86-64/fs-uae' 2>/dev/null; sleep 1
"$FSUAE" --floppy-drive-0="$IMG" --amiga-model=A500 --chip-memory=1024 --fast-memory=0 \
  --kickstart-file="$KICK" --state-dir="$STATE_DIR" --save-state-compression=0 \
  --joystick-port-0-mode=joystick --keyboard-key-space=action_joy_0_fire_button \
  --keyboard-key-f1=action_save_state_1 --keyboard-key-f2=action_save_state_2 \
  --keep-aspect=1 > "$OUT/fs-uae-title.log" 2>&1 &
PID=$!; sleep 6
WID=$(xdotool search --name "FS-UAE" | head -1); xdotool windowfocus --sync "$WID" 2>/dev/null
shot(){ xwd -id "$WID" -silent 2>/dev/null | convert xwd:- "$OUT/title-$1.png" 2>/dev/null; }
# wait for loader -> title (no input)
for t in 8 16 24 32; do sleep 8; shot "wait-${t}s"; done
xdotool key --window "$WID" F1 2>/dev/null; sleep 2; shot "title-F1"
# now press fire to enter game, save gameplay
for i in 1 2 3 4 5; do xdotool key --window "$WID" space 2>/dev/null; sleep 1; done
sleep 2; xdotool key --window "$WID" F2 2>/dev/null; sleep 2; shot "game-F2"
ls -la "$STATE_DIR"; kill $PID 2>/dev/null
