#!/usr/bin/env bash
# Builds the guest: the unmodified kernel of the pinned package, and an initramfs
# with BusyBox, dash, ip, ethtool and the serial agent. Two builds are identical.
#
#   tools/guest/build.sh <directory>    writes vmlinuz and guest.img
set -euo pipefail
source_directory=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1"
output=$(cd "$1" && pwd)
packages=/opt/guest

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
umask 022

dpkg-deb --extract "$packages/linux-image.deb" "$work/image"
install -m 644 "$work"/image/boot/vmlinuz-* "$output/vmlinuz"

# The guest needs no module, as long as the kernel has these drivers built in.
dpkg-deb --fsys-tarfile "$packages/linux-modules.deb" |
    tar -x -C "$work" --wildcards --no-anchored modules.builtin
builtin=$(find "$work" -name modules.builtin)
for driver in virtio_net virtio_pci; do
    grep -q "/$driver\.ko$" "$builtin" ||
        { echo "ERROR: $driver is not built into the guest kernel" >&2; exit 2; }
done

root="$work/root"
mkdir -p "$root"/{bin,dev,etc,proc,sys,tmp}
install -m 755 /bin/busybox "$root/bin/busybox"
ln -s dash "$root/bin/sh"
ln -s /bin/busybox "$root/init"
install -m 644 "$source_directory/inittab" "$root/etc/inittab"
install -m 755 "$source_directory/start.sh" "$root/etc/start.sh"
install -m 755 "$source_directory/agent.sh" "$root/agent"

# The shell of BusyBox runs its own small `ip` whatever PATH says. dash is the
# guest's sh, so that commands reach the real tools.
for tool in ip ethtool dash; do
    path=$(command -v "$tool")
    install -m 755 "$path" "$root/bin/$tool"
    ldd "$path" | grep -o '/[^ ]*' | while read -r library; do
        install -D -m 755 "$library" "$root$library"
    done
done

# The names are sorted and the times are fixed, so that only content matters.
cd "$root"
find . -exec touch --no-dereference --date=@0 {} +
find . -print0 | LC_ALL=C sort -z |
    cpio --quiet --null --create --format=newc --owner=0:0 --reproducible |
    gzip --no-name > "$output/guest.img"
