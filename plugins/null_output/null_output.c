/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The PlayPlay OS authors
 *
 * An output plugin that accepts frames and discards them. The template for
 * real output plugins, and what CI loads to check the ABI.
 */
#include "playplay/plugin_abi.h"

#include <stdlib.h>

typedef struct null_out {
    uint64_t frames;
} null_out;

static void* null_open(const char* config_json) {
    (void)config_json;
    return calloc(1, sizeof(null_out));
}

static int null_push(void* self, const pp_frame_view* frame) {
    (void)frame;
    ((null_out*)self)->frames++;
    return 0;
}

static void null_close(void* self) { free(self); }

static const pp_output_ops kOps = {null_open, null_push, null_close};

static const pp_plugin_info kInfo = {
    PP_PLUGIN_ABI_VERSION, PP_PLUGIN_OUTPUT, "null", "0.0.1", "GPL-3.0-or-later", &kOps,
};

PP_EXPORT const pp_plugin_info* pp_plugin_query(void) { return &kInfo; }
