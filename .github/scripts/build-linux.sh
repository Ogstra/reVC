#!/bin/bash
# Builds the game inside the Linux container picked in release.yml
set -e

export DEBIAN_FRONTEND=noninteractive
if [ -f /etc/apt/sources.list ] && grep -q 'archive\.ubuntu\.com' /etc/apt/sources.list; then
	sed -i 's|http://archive\.ubuntu\.com/ubuntu|http://azure.archive.ubuntu.com/ubuntu|g' /etc/apt/sources.list
fi
apt-get -o Acquire::Retries=5 update
apt-get -o Acquire::Retries=5 install -y --no-install-recommends \
	build-essential cmake ninja-build pkg-config libglfw3-dev libopenal-dev libmpg123-dev libsndfile1-dev

cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DLIBRW_PLATFORM=GL3 -DLIBRW_GL3_GFXLIB=GLFW
cmake --build build
chown -R "$HOST_UID:$HOST_GID" build
