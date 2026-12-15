/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The PlayPlay OS authors
 *
 * The plugin ABI. Hardware with a proprietary SDK (DeckLink, NDI, DekTec, AJA)
 * lives in a plugin that the engine loads at run time, so no vendor header or
 * binary is ever committed to this repository. The ABI is plain C so plugins
 * can be built with any compiler and kept apart from the engine.
 *
 * Whether a plugin that uses a proprietary SDK may be loaded into the GPL
 * engine process, or must run in its own process, is an open licensing
 * question. See docs/licensing.md before writing one.
 */
#ifndef PLAYPLAY_PLUGIN_ABI_H
#define PLAYPLAY_PLUGIN_ABI_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PP_PLUGIN_ABI_VERSION 1u

#if defined(__GNUC__)
#define PP_EXPORT __attribute__((visibility("default")))
#else
#define PP_EXPORT
#endif

typedef enum pp_plugin_kind {
    PP_PLUGIN_OUTPUT = 1, /* SDI, NDI, ST 2110, encoder hand-off */
    PP_PLUGIN_INPUT = 2,  /* capture cards, network sources */
} pp_plugin_kind;

typedef enum pp_memory_kind {
    PP_MEMORY_CPU = 0,
    PP_MEMORY_DMABUF = 1, /* GPU frame shared as a DMA-BUF file descriptor */
} pp_memory_kind;

/* A read-only view of one frame handed to an output plugin. */
typedef struct pp_frame_view {
    uint32_t width, height;
    uint32_t pixel_format; /* matches playplay::core::PixelFormat */
    uint32_t colour, transfer, field_order;
    int64_t rate_num, rate_den;
    int64_t index; /* frame number on the house clock */
    uint32_t memory; /* pp_memory_kind */
    const void* data; /* PP_MEMORY_CPU */
    int dmabuf_fd;    /* PP_MEMORY_DMABUF */
    uint32_t stride;
} pp_frame_view;

typedef struct pp_output_ops {
    /* Open a device. `config_json` is the plugin's own settings. NULL on failure. */
    void* (*open)(const char* config_json);
    /* Queue one frame for output. Must not block past the frame's deadline. 0 = ok. */
    int (*push_frame)(void* self, const pp_frame_view* frame);
    void (*close)(void* self);
} pp_output_ops;

typedef struct pp_plugin_info {
    uint32_t abi_version; /* PP_PLUGIN_ABI_VERSION */
    uint32_t kind;        /* pp_plugin_kind */
    const char* name;
    const char* version;
    const char* license; /* SPDX identifier of the plugin's own code */
    const pp_output_ops* output; /* set when kind == PP_PLUGIN_OUTPUT */
} pp_plugin_info;

/* Every plugin exports this one symbol. */
typedef const pp_plugin_info* (*pp_plugin_query_fn)(void);
#define PP_PLUGIN_QUERY_SYMBOL "pp_plugin_query"

#ifdef __cplusplus
}
#endif

#endif /* PLAYPLAY_PLUGIN_ABI_H */
