#!/bin/bash

XR_RUNTIME_JSON="/home/micaiah/.local/share/Steam/steamapps/common/SteamVR/steamxr_linux64.json" \
SHADVR_OPENXR=1 ./build/shadps4   -g "/run/media/micaiah/iscsi/PS4Dumps/CUSA12431/eboot.bin"   2>&1 | tee ~/shadvr-astro.log
