// SPDX-License-Identifier: MIT
#include "zm_app.h"
static const zm_core_t* core;
static zm_app_t app;
static int start(const zm_core_t* value) {
    if (!value || value->size < offsetof(zm_core_t, app_done) + sizeof(value->app_done) ||
        !value->resource_release || !value->app_done) return ZM_ERROR;
    core = value; core->resource_release(0); return ZM_OK;
}
static int command(uint8_t cmd, const uint8_t* data, uint16_t length) {
    (void)data;
    if (cmd != 0x7b || length) return ZM_ERROR;
    const uint8_t ok = 1;
    int result = core->reply(0xfb, &ok, 1);
    if (result == ZM_OK) core->app_done();
    return result;
}
int main(int argc, char* argv[]) {
    if (argc < 3) return 0;
    app.size = sizeof(app); app.abi_major = 1; app.abi_minor = 6;
    app.name = "Metal Slug memory preparation"; app.version = "1.0";
    app.command_first = app.command_last = 0x7b;
    app.start = start; app.command = command;
    *(const zm_app_t**)argv[2] = &app;
    return ZM_APP_ABI_MAJOR;
}
