#!/bin/sh
# Builds bupboop.js/.wasm (BupChip + EMPTY-32). Run from the repo root:
#   docker run --rm -v "<repo>:/src" -w /src/bupboop emscripten/emsdk:3.1.8 sh build.sh
set -e
S=../synth
# The synth as it would run on an RP2354A (520K RAM): 40 partials and smaller pools. The engine's code is not changed.
E=/tmp/synth; rm -rf $E; cp -r $S $E
sed -i 's/^#define LA_PARTIALS .*/#define LA_PARTIALS 40u/; s/^#define LA_STR_RINGS .*/#define LA_STR_RINGS 16u/; s/^#define LA_QX_READERS .*/#define LA_QX_READERS 20u/' $E/src/engine/la_config.h
O=/tmp/obj; mkdir -p $O
STAMP=$(date -u +%y%m%d%H%M); echo "sound chip build $STAMP"
{
  echo 'static const unsigned char empty32_bank[] = {'
  od -An -v -tu1 $E/bank/bank_qx.bin | sed 's/  */,/g; s/^,//; s/$/,/'
  echo '};'
  echo 'static const unsigned char empty32_hybrid[] = {'
  od -An -v -tu1 $E/bank/gm_hybrid.bin | sed 's/  */,/g; s/^,//; s/$/,/'
  echo '};'
} > $O/empty32_banks.h

INC="-I$O -I$E/src/engine -I$E/src/mt32 -I$E/src/gs -I$E/src/platform/common -I$E/tables"
for f in $E/src/engine/*.c $E/src/mt32/*.c $E/src/gs/*.c empty32_glue.c; do
  emcc -std=gnu99 -O3 -DLA_GM_PARTIAL_CAP=40u -DBUILD_STAMP=${STAMP}u $INC -c $f -o $O/e_$(basename $f .c).o
done
emcc -std=gnu99 -O2 $INC -Dfopen=empty32_fopen -c $E/src/platform/common/bankfile.c -o $O/e_bankfile.o
emcc -std=gnu99 -O3 -c arm7800.c -o $O/arm7800.o
# (the Williams board driver, natively: wsnd.c with -DNATIVE; its ROM comes with the uploaded driver)
emcc -std=gnu99 -O3 -DNATIVE -c wsnd.c -o $O/wsnd.o
# (the sound chip's driver: a second copy of the same ARM, snd_*)
emcc -std=gnu99 -O3 -Darm_Rom=snd_Rom -Darm_CpuRam=snd_CpuRam -Darm_MariaRam=snd_MariaRam -Darm_Insns=snd_Insns -Darm_Bad=snd_Bad -Darm_Param=snd_Param -Darm_Window=snd_Window -Darm_WindowAt=snd_WindowAt -Darm_WindowLen=snd_WindowLen -Darm_Result=snd_Result -Darm_Start=snd_Start -Darm_Call=snd_Call -Darm_ResultPtr=snd_ResultPtr -c arm7800.c -o $O/sndarm.o
for f in coretone/*.c BupChip.c; do emcc -c $f -o $O/b_$(basename $f .c).o; done

emcc -O2 $O/*.o -o bupboop.js -s EXPORTED_FUNCTIONS="['_malloc','_free',\
'_bupchip_GetBupChipBuffer','_bupchip_SetMusicBufferValue','_bupchip_ProcessAudioCommand',\
'_bupchip_Process','_bupchip_GetMusicBuffer','_bupchip_GetMusicSize','_bupchip_StateLoaded',\
'_bupchip_GetFlags','_bupchip_SetFlags','_bupchip_GetVolumeValue','_bupchip_SetVolumeValue',\
'_bupchip_GetCurrentSong','_bupchip_SetCurrentSong','_bupchip_Unpack',\
'_empty32_Reset','_empty32_Write','_empty32_IsFull','_empty32_Render','_empty32_GetDropped','_empty32_GetMode',\
'_empty32_Command','_empty32_Data','_empty32_PlayerStatus','_empty32_Meter','_empty32_GetSongLen','_empty32_DriverOn','_empty32_DriverLoad','_empty32_Frame','_empty32_Build',\
'_arm_Rom','_arm_CpuRam','_arm_MariaRam','_arm_Param','_arm_Start','_arm_Call','_arm_Window','_arm_WindowAt','_arm_WindowLen','_arm_Insns','_arm_Result','_arm_Bad']"
cp bupboop.js bupboop.wasm ../site/deploy/js/
