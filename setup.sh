#!/bin/sh
# the folders are for reading; the build scripts expect the files side by side: copies them to build/tree
cd "$(dirname "$0")" && mkdir -p build/tree && for d in runtime recompiler tests; do cp -pr $d/. build/tree/; done &&
cp -pr tools 3ds docs .gitignore build/tree/ && cp -p docs/INSTALL_DEVKITPRO.md README.md build/tree/ && echo "ready: cd build/tree"
