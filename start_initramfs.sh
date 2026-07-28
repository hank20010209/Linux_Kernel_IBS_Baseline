#! /bin/sh
qemu-system-x86_64 \
  -kernel arch/x86/boot/bzImage \
  -initrd ../buildroot/buildroot/output/images/rootfs.cpio \
  -append "console=ttyS0 loglevel=7 rdinit=/sbin/init nokaslr" \
  -nographic -m 4G -smp 4 \
  -cpu host -enable-kvm
