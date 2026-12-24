#!/bin/sh
# warmtest.sh: on the Deck, the shader warm-up test: a lap from an empty shader cache (records the inputs), the
# compiled shaders deleted (as an update does), then a lap that should find them warmed
cd ~/redline-test || exit 1
rm -rf build/shadercache.prev; mv build/shadercache build/shadercache.prev 2>/dev/null
python3 deckdrive.py warmA --seconds 30 VIDEOMODE=480
find build/shadercache \( -name '*.vs' -o -name '*.ps' \) -delete
ls build/shadercache > warm.between
python3 deckdrive.py warmB --seconds 30 VIDEOMODE=480
echo finished
