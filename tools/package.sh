#!/bin/bash
# Lays the build out as on the SD card, checks it and zips it.
set -e
cd "$(dirname "$0")/.."
V=1.1.0; Z=discordnx-1_1_0.zip; D=dist/sd; rm -rf dist; mkdir -p $D/atmosphere/contents/4200000000D15C0D $D/switch/discordnx $D/switch/.overlays $D/config/discordnx/licenses
cp build-nx/exefs.nsp $D/atmosphere/contents/4200000000D15C0D/exefs.nsp
printf '{\n  "name": "Discord NX",\n  "tid": "4200000000D15C0D",\n  "requires_reboot": false\n}\n' > $D/atmosphere/contents/4200000000D15C0D/toolbox.json
cp build-nx/discordnx.nro $D/switch/discordnx/
cp build-nx/discordnx.ovl $D/switch/.overlays/
cp dist-src/README.txt $D/config/discordnx/README.txt
L=$D/config/discordnx/licenses
cp third_party/libdave/LICENSE $L/libdave.txt; cp third_party/mlspp/LICENSE $L/mlspp.txt; cp third_party/boringssl/LICENSE $L/boringssl.txt
cp third_party/opus/COPYING $L/opus.txt; cp third_party/libtesla/LICENSE $L/libtesla-gpl2.txt
cp LICENSE $L/gpl3.txt
head -23 third_party/qrcodegen/qrcodegen.h > $L/qrcodegen.txt
printf 'stb_truetype: public domain, by Sean Barrett.\nlibnx: ISC license, by the libnx Authors (switchbrew).\nRoot certificates: from the Mozilla CA list, MPL 2.0.\nThe log file page: after SteamNX, LGPL-2.1-or-later, by Modforge.\nEverything else: Copyright 2026 Modforge, GPL-3.0, see gpl3.txt.\n' > $L/other.txt
find dist -name '.DS_Store' -o -name '*token.txt' | grep . && exit 1
cp dist-src/README.txt dist/sd/README.txt; rm $D/config/discordnx/README.txt
(cd $D && find . -type f | sort | xargs touch -d '2026-12-23T00:00:00Z' && zip -0 -X -q -r ../$Z README.txt atmosphere config switch)
tar cz --exclude='build-*' --exclude=dist --exclude=third_party/boringssl/{fuzz,pki,rust,docs,infra,bench,util,_agents} --exclude='third_party/boringssl/third_party/*/test*' --exclude=third_party/json --exclude=third_party/opus/{dnn,doc,tests} --exclude=third_party/libdave/{js,samples} --exclude='*test_corpora*' --exclude=third_party/boringssl/crypto/cipher/test --exclude='*.txt.gz' -f dist/discordnx-$V-source.tar.gz LICENSE CMakeLists.txt BUILDING.txt BORINGSSL_VERSION cmake dist-src src test tools third_party
ls -la dist; (cd dist && sha256sum *.zip *.tar.gz); unzip -v dist/$Z
