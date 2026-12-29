DBY-W09 compatibility with Adreno Vulkan 512.781.0
=================================================

The kernel interfaces checked below do not identify a required KGSL backport
for this driver. The MANGMI Pocket Max ships the driver on 4.19.157-perf+.
First test the Vulkan userspace driver on the existing DBY-W09 kernel before
changing KGSL.

Inputs
------

* MANGMI Pocket Max stock Android 13 firmware
  ``v1.0.39_user.20260316.zip``. The archive's ``ufs/boot.img`` contains the
  kernel and four base device trees. The kernel image SHA-256 is
  ``68694ccd4fa7d5e9520fe4c090ceb025f4cd845d124fb554fe4fde4c60abe937``.
* Huawei DBY-W09 stock boot image. Its kernel banner also reports
  ``4.19.157-perf+``.
* The DBY-W09 experimental kernel at ``d0fed01ba0fc`` (4.19.325), based on
  the LineageOS 24.0 experimental branch. There was no DBY-W09 4.19.235
  checkout available for this comparison.

Kernel interface comparison
---------------------------

The complete encoded commands at each populated index in
``kgsl_ioctl_funcs`` and ``kgsl_compat_ioctl_funcs`` match across all three
kernels. There are 44 native and 43 compat commands. The comparison used the
tables from the two stock kernel images after recovering kallsyms and the
tables from the DBY-W09 experimental build's ``vmlinux``. This checks ioctl
numbers, directions and encoded argument sizes.

The MANGMI and Huawei stock Adreno property dispatch tables have the same
14 property IDs. The experimental source registers the same set. In
particular, the MANGMI Adreno dispatcher does not handle property ``0x2a``
(``KGSL_PROP_VK_DEVICE_ID``). The POCO F3 backport adding that property
(``3ebc466bcc5b`` in PocoF3Releases/kernel_xiaomi_sm8250) is therefore not
a prerequisite shown by the working MANGMI setup.

The MANGMI kernel uses KGSL with IOMMU, ION, shared DMA buffers and sync
files. Its embedded config has no DMA-BUF heaps option, and the kernel
symbols contain no ``dma_heap_add``. The experimental DBY-W09 config has
ION enabled and DMA-BUF heaps disabled. In the stock device trees checked,
both GPUs have chip ID ``0x06050002``, UBWC mode 4, highest bank bit 16
and a minimum access length of 32.

Runtime validation
------------------

Table equality establishes that the compared interfaces are present. Runtime
validation still needs to cover buffer import, command submission and fence
handling, as well as the Android vendor library dependencies and allocator.
Use the stock Huawei Vulkan driver as a control and run the candidate driver
on the same experimental kernel. Confirm ``driverVersion`` is ``512.781.0``
and run an actual draw with a submitted queue and a completed fence. If the
candidate fails, record the first failing library load, ION operation or
KGSL ioctl, including its error code, before selecting a change to backport.
No DBY-W09 runtime result was available for this comparison.

References
----------

* MANGMI firmware: https://mangmi.com/pages/download
* Matching Pocket Max Vulkan runtime report:
  https://fauxvkdb.canonspike.com/report/416.json
