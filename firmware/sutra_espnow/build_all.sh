#!/bin/sh
# Compile every role for both boards (no upload). Usage: ./build_all.sh
cd "$(dirname "$0")" || exit 1
for fqbn in esp32:esp32:esp32c3:CDCOnBoot=cdc esp32:esp32:esp32; do
  for role in 0 1 2; do
    echo "== $fqbn role=$role"
    arduino-cli compile --fqbn "$fqbn" \
      --build-property "compiler.cpp.extra_flags=-DSUTRA_ROLE=$role -DNODE_ID=1" \
      --build-path "/tmp/sutra_build_${role}_$(echo $fqbn | tr ':=' '__')" . 2>&1 | grep -E "error|Sketch uses|Global variables" 
  done
done
