#! /bin/sh
qemu-system-x86_64 \
  -kernel arch/x86/boot/bzImage \
  -drive file=../buildroot/buildroot/output/images/rootfs.ext4,format=raw,if=virtio \
  -append "console=ttyS0 loglevel=7 rdinit=/sbin/init nokaslr root=/dev/vda rw rootfstype=ext4" \
  -nographic -m 4G -smp 4 \
  -cpu host -enable-kvm
