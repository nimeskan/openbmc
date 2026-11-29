/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */ /* license tag; the note lets non-GPL programs include this header */
/*
 * fuart.h: the contract between the fuart driver and user-space programs.
 *
 * Both sides include this same file: fuart.c (the kernel module) and
 * fuartctl.c (the command-line tool). It defines the structs that travel
 * through ioctl() and the ioctl command numbers. Once programs use it,
 * treat it as a fixed ABI: add new things, never change existing ones.
 */
#ifndef _UAPI_LINUX_FUART_H                  /* include guard: skip everything if this file was already included */
#define _UAPI_LINUX_FUART_H                  /* mark the file as included */

#include <linux/ioctl.h>                     /* the _IO, _IOR and _IOW macros that build ioctl numbers */
#include <linux/types.h>                     /* __u8, __u32, __u64: the same size in kernel and user space */

#define FUART_PARITY_NONE  0                 /* no parity bit on the line */
#define FUART_PARITY_ODD   1                 /* parity bit makes the count of 1-bits odd */
#define FUART_PARITY_EVEN  2                 /* parity bit makes the count of 1-bits even */

#define FUART_F_LOOPBACK   (1 << 0)          /* flag bit 0: TX is wired back to RX */
#define FUART_F_ALL        FUART_F_LOOPBACK  /* every flag this version knows; the kernel rejects others */

struct fuart_config {                        /* the line settings, passed by GET_CONFIG and SET_CONFIG */
	__u32 baud;                          /* bits per second, 50..4000000 */
	__u8  data_bits;                     /* data bits per character, 5..8 */
	__u8  parity;                        /* one of FUART_PARITY_* */
	__u8  stop_bits;                     /* 1 or 2 */
	__u8  flags;                         /* any of FUART_F_* OR-ed together */
};                                           /* 4 + 4 x 1 = 8 bytes, with no padding holes */

struct fuart_stats {                         /* counters, read by GET_STATS */
	__u64 tx_bytes;                      /* characters sent on the line */
	__u64 rx_bytes;                      /* characters put in the RX FIFO */
	__u64 overruns;                      /* characters dropped because the RX FIFO was full */
};                                           /* 3 x 8 = 24 bytes */

#define FUART_IOC_MAGIC       0xF5           /* our driver's "type" byte; not taken in Linux 6.18's ioctl-number.rst */
#define FUART_IOC_GET_CONFIG  _IOR(FUART_IOC_MAGIC, 1, struct fuart_config) /* command 1: kernel -> user, 8 bytes = 0x8008F501 */
#define FUART_IOC_SET_CONFIG  _IOW(FUART_IOC_MAGIC, 2, struct fuart_config) /* command 2: user -> kernel, 8 bytes = 0x4008F502 */
#define FUART_IOC_GET_STATS   _IOR(FUART_IOC_MAGIC, 3, struct fuart_stats)  /* command 3: kernel -> user, 24 bytes = 0x8018F503 */
#define FUART_IOC_FLUSH       _IO(FUART_IOC_MAGIC, 4)                       /* command 4: no argument = 0x0000F504 */

#endif                                       /* end of the include guard */
