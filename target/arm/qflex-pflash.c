/*
 * qflex-pflash.c - dump the boot flash of QEMU's virt machine for gem5
 * checkpoints
 *
 * Called by generate_gem5_checkpoint() (migration/savevm.c), next to
 * gem5_dump_ram() and gem5_dump_gic(). Writes
 *   <gem_dir>/system.physmem.store0.pmem  the content of the two banks
 *   <gem_dir>/flash-info.json             the parameters of the two banks
 *
 * Why this dump is needed
 * -----------------------
 * QEMU virt has two CFI flash banks at address 0 (virt_flash_create1() in
 * hw/arm/virt.c): virt.flash0 holds the firmware (loaded with -bios or a
 * pflash drive), virt.flash1 the EFI variables. gem5 models them as one
 * CfiMemory (QFlex_Virt_Base in src/dev/arm/RealView.py), so the two banks
 * are written one after the other into one memory store, store0. Without
 * the content gem5 restores an empty flash, and an EFI variable write
 * hangs the guest.
 *
 * What is dumped
 * --------------
 * Raw QEMU state, no conversion. The banks are found by the names of their
 * RAMBlocks; each RAMBlock belongs to a pflash_cfi01 device, whose QOM
 * properties are written to flash-info.json:
 *   num-blocks, sector-length  erase blocks and their size in bytes
 *   width, device-width,       bank width and chip width in bytes (the
 *   max-device-width           bank is width / device-width chips)
 *   id0..id3                   identifiers returned in read-ID / CFI
 *                              query mode (manufacturer, device, ...)
 *   big-endian                 byte order of the flash interface
 * plus each bank's name, type and size. gem5 (qflex_system.py) builds its
 * CfiMemory from them and checks that the banks can be one CfiMemory.
 *
 * Read-array mode
 * ---------------
 * gem5 restores the flash in read-array mode. A bank in the middle of a
 * command (program, erase, status or CFI query) would come back in another
 * state, so the dump stops with an error then (QEMU only maps the flash
 * directly, "romd", in read-array mode).
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qapi/qmp/qdict.h"
#include "qapi/qmp/qlist.h"
#include "qapi/qmp/qjson.h"
#include "qom/object.h"
#include "exec/memory.h"
#include "exec/cpu-common.h"
#include "exec/ramblock.h"
#include "hw/block/qflex-pflash.h"
#include <zlib.h>

/* Identifies the file format; bump the revision when a field changes. */
#define QFLEX_PFLASH_FORMAT   "qemu-pflash-dump"
#define QFLEX_PFLASH_REVISION 1

/* The two banks, in address order (the order of store0). */
static const char *const banks[] = { "virt.flash0", "virt.flash1" };
#define NBANKS ARRAY_SIZE(banks)

/* Integer QOM properties of a pflash_cfi01 device that are dumped. */
static const char *const uint_props[] = {
    "num-blocks", "sector-length", "width", "device-width",
    "max-device-width", "id0", "id1", "id2", "id3",
};

/* Write the content of the banks, gzipped like the RAM, to store0. */
static bool dump_content(const char *gem_dir, RAMBlock *const *blocks,
                         Error **errp)
{
    char path[307];
    snprintf(path, sizeof(path), "%s/system.physmem.store0.pmem", gem_dir);

    gzFile gz = gzopen(path, "wb1");
    if (!gz) {
        error_setg(errp, "Could not create flash dump file: %s", path);
        return false;
    }
    for (size_t i = 0; i < NBANKS; i++) {
        if (gzwrite(gz, blocks[i]->host, blocks[i]->used_length) !=
            (int)blocks[i]->used_length) {
            int zerr;
            error_setg(errp, "Could not write flash dump: %s",
                       gzerror(gz, &zerr));
            gzclose(gz);
            return false;
        }
    }
    if (gzclose(gz) != Z_OK) {
        error_setg(errp, "Could not close flash dump file: %s", path);
        return false;
    }
    fprintf(stderr, "[gem5_chkpt] flash dumped to %s\n", path);
    return true;
}

/* Write the QOM properties of the banks' devices to flash-info.json. */
static bool dump_info(const char *gem_dir, RAMBlock *const *blocks,
                      Error **errp)
{
    char path[307];
    snprintf(path, sizeof(path), "%s/flash-info.json", gem_dir);

    QDict *top = qdict_new();
    qdict_put_str(top, "format", QFLEX_PFLASH_FORMAT);
    qdict_put_int(top, "revision", QFLEX_PFLASH_REVISION);
    QList *list = qlist_new();
    qdict_put(top, "banks", list);

    for (size_t i = 0; i < NBANKS; i++) {
        /* the pflash_cfi01 device that owns the bank's memory */
        Object *dev = memory_region_owner(blocks[i]->mr);
        Error *err = NULL;
        QDict *b = qdict_new();
        qlist_append(list, b);

        qdict_put_str(b, "name", banks[i]);
        qdict_put_str(b, "type", object_get_typename(dev));
        qdict_put_int(b, "size", blocks[i]->used_length);
        for (size_t j = 0; j < ARRAY_SIZE(uint_props); j++) {
            uint64_t v = object_property_get_uint(dev, uint_props[j], &err);
            if (err) {
                error_propagate_prepend(errp, err, "%s: ", banks[i]);
                qobject_unref(top);
                return false;
            }
            qdict_put_int(b, uint_props[j], v);
        }
        bool be = object_property_get_bool(dev, "big-endian", &err);
        if (err) {
            error_propagate_prepend(errp, err, "%s: ", banks[i]);
            qobject_unref(top);
            return false;
        }
        qdict_put_bool(b, "big-endian", be);
    }

    GString *json = qobject_to_json_pretty(QOBJECT(top), true);
    qobject_unref(top);
    FILE *f = fopen(path, "w");
    if (!f) {
        error_setg(errp, "Could not create flash info file: %s", path);
        g_string_free(json, true);
        return false;
    }
    fwrite(json->str, 1, json->len, f);
    fclose(f);
    g_string_free(json, true);
    fprintf(stderr, "[gem5_chkpt] flash parameters dumped to %s\n", path);
    return true;
}

bool gem5_dump_flash(const char *gem_dir, Error **errp)
{
    RAMBlock *blocks[NBANKS];

    for (size_t i = 0; i < NBANKS; i++) {
        blocks[i] = qemu_ram_block_by_name(banks[i]);
        if (!blocks[i]) {
            error_setg(errp, "No RAMBlock %s for the gem5 flash dump "
                       "(see 'info ramblock')", banks[i]);
            return false;
        }
        if (!memory_region_is_romd(blocks[i]->mr)) {
            error_setg(errp, "%s is not in read-array mode: the guest is "
                       "using the flash", banks[i]);
            return false;
        }
    }
    return dump_content(gem_dir, blocks, errp) &&
           dump_info(gem_dir, blocks, errp);
}
