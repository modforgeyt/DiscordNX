#!/bin/bash
# Runs a command in the source folder inside the official devkitPro image:  tools/nx.sh 'ninja -C build-nx'
cd "$(dirname "$0")/.." || exit 1
exec docker run --rm -v "$PWD:/src" -w /src devkitpro/devkita64:20260219 bash -c \
  "source /etc/profile; export PATH=\$PATH:/opt/devkitpro/devkitA64/bin:/opt/devkitpro/tools/bin; $*"
