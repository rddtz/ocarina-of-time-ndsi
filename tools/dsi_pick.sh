#!/bin/sh
# dsi_pick.sh TAG X Y START COUNT STEP "GAME_EXTRA": probe build (RSP_PICK_X/Y) that lists the triangles over DS pixel
# (X, Y) every 64 frames on the bottom screen; captures COUNT shots STEP s apart from START s, then saves
# $PICK_OUT/TAG_sN.png = top screen with the pixel marked + bottom screen. Needs Pillow.
cd "$(dirname "$0")/.."
S=${PICK_OUT:-/tmp/oot-ndsi-pick}; mkdir -p $S
rm -f dsi/build/game/src/overlays/gamestates/ovl_opening/*.o; touch renderer/src/*.c dsi/src/*.c
gtimeout 900 make -C dsi -j10 DSI_CONSOLE=1 DSI_KEYS="$PICK_KEYS" GAME_EXTRA="${PICK_BOOT--DPORT_DEBUG_BOOT} -DDSI_QUIET=1 $7" NDS_EXTRA="-DRSP_PICK_X=$2 -DRSP_PICK_Y=$3 $PICK_EXTRA" 2>&1 | grep -iE "error|overflow"
pkill -9 -f MacOS/melonDS; sleep 1; rm -f $S/$1_*.png
/Applications/melonDS.app/Contents/MacOS/melonDS dsi/oot.nds >/dev/null 2>&1 &
sleep $4
i=0; while [ $i -lt $5 ]; do i=$((i+1)); ID=$(dsi/build/melon_winid); screencapture -x -o -l $ID $S/$1_$i.png; sleep $6; done
pkill -9 -f MacOS/melonDS
${PICK_PY:-python3} - "$S" "$1" "$5" "$2" "$3" <<'P'
import sys
from PIL import Image, ImageDraw
S,tag,n,px,py=sys.argv[1],sys.argv[2],int(sys.argv[3]),int(sys.argv[4]),int(sys.argv[5])
for i in range(1,n+1):
    im=Image.open(f'{S}/{tag}_{i}.png').convert('RGB'); W,H=im.size; SH=(H-56)//2; SW=SH*4//3; x0=(W-SW)//2
    top=im.crop((x0,56,x0+SW,56+SH)).resize((512,384)); bot=im.crop((x0,56+SH,x0+SW,56+2*SH)).resize((512,384))
    d=ImageDraw.Draw(top); X,Y=px*2,py*2; d.line((X-10,Y,X+10,Y),fill=(255,0,255)); d.line((X,Y-10,X,Y+10),fill=(255,0,255))
    sh=Image.new('RGB',(1024,384)); sh.paste(top,(0,0)); sh.paste(bot,(512,0)); sh.save(f'{S}/{tag}_s{i}.png')
P
echo done
