/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The PlayPlay OS authors */
#include "playplay/plugin_abi.h"

#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char** argv) {
    if (argc < 2)
        return 2;
    void* h = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        fprintf(stderr, "dlopen: %s\n", dlerror());
        return 1;
    }
    pp_plugin_query_fn q = (pp_plugin_query_fn)dlsym(h, PP_PLUGIN_QUERY_SYMBOL);
    if (!q)
        return 1;
    const pp_plugin_info* info = q();
    if (!info || info->abi_version != PP_PLUGIN_ABI_VERSION || info->kind != PP_PLUGIN_OUTPUT ||
        !info->output || strcmp(info->name, "null") != 0)
        return 1;
    void* dev = info->output->open("{}");
    pp_frame_view v;
    memset(&v, 0, sizeof v);
    v.dmabuf_fd = -1;
    int rc = dev ? info->output->push_frame(dev, &v) : 1;
    if (dev)
        info->output->close(dev);
    dlclose(h);
    puts(rc == 0 ? "ok" : "push failed");
    return rc;
}
