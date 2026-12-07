#!/bin/bash
# The library and the self-test, built for the container itself and run on lavapipe.
set -euo pipefail
mkdir -p /work/build
cd /work/build
g++ -std=c++17 -O1 -g -Wall -Wno-unused-function -I/work/include -I/work/src -I/usr/include/glslang \
    /work/src/glesvk_core.cpp /work/src/glesvk_gl.cpp /work/src/glesvk_xlate.cpp /work/example/scene.cpp /work/example/panel.cpp /work/example/main_host.cpp \
    -o example -lglslang-default-resource-limits -lglslang -lSPIRV -lMachineIndependent -lGenericCodeGen -lOSDependent -lSPIRV-Tools-opt -lSPIRV-Tools -lvulkan -lpthread
./example
