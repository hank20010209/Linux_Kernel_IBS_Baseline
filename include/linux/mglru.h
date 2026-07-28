/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LINUX_MGLRU_H
#define _LINUX_MGLRU_H

#include <linux/types.h>

#ifndef IBS_DATA_SRC_UNKNOWN
#define IBS_DATA_SRC_UNKNOWN 0
#endif

#ifndef IBS_DATA_SRC_LOC_CACHE
#define IBS_DATA_SRC_LOC_CACHE 2
#endif

#ifndef IBS_DATA_SRC_DRAM
#define IBS_DATA_SRC_DRAM 3
#endif

#ifndef IBS_DATA_SRC_REM_CACHE
#define IBS_DATA_SRC_REM_CACHE 4
#endif

#ifndef IBS_DATA_SRC_IO
#define IBS_DATA_SRC_IO 7
#endif

#ifndef IBS_DATA_SRC_EXT_MEM
#ifdef IBS_DATA_SRC_EXT_EXT_MEM
#define IBS_DATA_SRC_EXT_MEM IBS_DATA_SRC_EXT_EXT_MEM
#else
#define IBS_DATA_SRC_EXT_MEM 8 /* e.g. CXL/extended memory */
#endif
#endif

#ifdef CONFIG_LRU_GEN
struct folio;

#else

#endif

#endif /* _LINUX_MGLRU_H */
