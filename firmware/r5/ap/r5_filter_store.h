#ifndef R5_FILTER_STORE_H
#define R5_FILTER_STORE_H
#include "r5_filter_file.h"
/* Each operation creates and closes its own anchored eMMC directory. A worker
 * serializes these operations with boot import and selection-sidecar writes. */
int r5_filter_store_available(void);
/* Returns 0 on valid R5CUST5 index, 1 on absent (ENOENT), 2 on invalid/legacy
 * format (e.g. residual R5CUST4), -1 on I/O error. Reads only header/TOC/names (<4 KiB). */
int r5_filter_store_index(struct r5f_index *);
/* Streaming whole-package replacement: read 16 KiB chunks from source callback ->
 * R5NATIVE.NEW, fsync, full streaming CRC32 + record + MLUT validation via pread,
 * atomic renameat to R5NATIVE.BIN, directory fsync. Peak heap <= 16 KiB. */
int r5_filter_store_publish_stream(int (*read_next)(void *,uint8_t *,size_t,size_t *),
                                   void *ctx,struct r5f_index *index,uint32_t *out_bytes);
int r5_filter_store_read(const struct r5f_index *,unsigned,uint8_t [R5F_COMPACT],uint8_t [R5F_PREVIEW_WIRE]);
int r5_filter_store_read_mlut(const struct r5f_index *,unsigned,uint8_t [R5F_MLUT_RAW]);
int r5_filter_store_selection(unsigned *,int write);
int r5_filter_store_video_mlut(unsigned *,int write);
#endif
