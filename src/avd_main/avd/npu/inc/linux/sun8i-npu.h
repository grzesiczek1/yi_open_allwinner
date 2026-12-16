/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
/*
 * /dev/npu: Allwinner V831 NPU (NVDLA nv_small based), minimal uAPI.
 *
 * mmap offset 0, length NPU_REG_SIZE: the register window (uncached).
 * ALLOC returns a physically contiguous buffer: its bus address (what the
 * NPU is programmed with) and an mmap offset for CPU access.
 */
#ifndef _UAPI_LINUX_SUN8I_NPU_H
#define _UAPI_LINUX_SUN8I_NPU_H
#include <linux/ioctl.h>
#include <linux/types.h>

#define NPU_REG_SIZE	0x20000

struct npu_alloc {
	__u32 size;		/* in: bytes */
	__u32 handle;		/* out */
	__u64 dma_addr;		/* out: address for the NPU */
	__u64 mmap_offset;	/* out: offset for mmap() on /dev/npu */
};

struct npu_wait {
	__u32 mask;		/* in: status bits (GLB 0x100c) that must all be set */
	__u32 timeout_ms;	/* in */
	__u32 status;		/* out: status register when done (or at timeout) */
	__u32 elapsed_us;	/* out */
};

#define NPU_IOC_ALLOC	_IOWR('N', 0, struct npu_alloc)
#define NPU_IOC_FREE	_IOW('N', 1, __u32)		/* handle */
#define NPU_IOC_RESET	_IO('N', 2)			/* pulse both resets */
#define NPU_IOC_SET_RATE _IOW('N', 3, __u32)		/* Hz */
#define NPU_IOC_GET_RATE _IOR('N', 4, __u32)
#define NPU_IOC_WAIT	_IOWR('N', 5, struct npu_wait)	/* poll status, then clear it */

#endif
