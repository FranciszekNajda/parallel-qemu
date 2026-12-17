/*
 * qflex-pflash.h - dump the boot flash of QEMU's virt machine for gem5
 * checkpoints (see target/arm/qflex-pflash.c).
 */
#ifndef HW_BLOCK_QFLEX_PFLASH_H
#define HW_BLOCK_QFLEX_PFLASH_H

#include "qapi/error.h"

/*
 * Write <gem_dir>/system.physmem.store0.pmem (the content of the two flash
 * banks) and <gem_dir>/flash-info.json (their parameters). Returns false
 * and sets errp on error.
 */
bool gem5_dump_flash(const char *gem_dir, Error **errp);

#endif /* HW_BLOCK_QFLEX_PFLASH_H */
