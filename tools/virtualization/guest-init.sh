#!/bin/sh
set -eu
export PATH=/bin

# The runtime and assets disks are read-only. Mutable files live in the VM snapshot.
if [ ! -c /dev/null ]; then
    mount -n -t devtmpfs devtmpfs /dev
fi
mount -n -t proc proc /proc
mount -n -t sysfs sysfs /sys
mount -n -t tmpfs -o mode=0755 tmpfs /run
mount -n -t ext4 -o ro,noload /dev/vdb /data
mkdir -p /run/tmp /run/save
mkdir -m 0700 /run/xdg

export TMPDIR=/run/tmp XDG_RUNTIME_DIR=/run/xdg XDG_CACHE_HOME=/run/cache SDL_AUDIODRIVER=dummy
export MHGU_GAME_DIR=/data MHGU_GAME_LIB=/opt/mhgu/mhgugame.so MHGU_SAVE_DIR=/run/save
export MHGU_TAS_INTERACTIVE=1 MHGU_TAS_VM_VSOCK=1 VK_DRIVER_FILES=/opt/mhgu/lavapipe.json
export LD_LIBRARY_PATH=/opt/mhgu/lib
if [ -d /opt/mhgu/starting-save ]; then
    cp -R /opt/mhgu/starting-save/. /run/save/
fi

cd /run
status=0
/opt/mhgu/mhgurecomp || status=$?
printf 'MHGURecomp exited with status %s\n' "$status"
# Leave PID 1 alive until the launcher shuts down the VM.
exec sleep infinity
