#include <switch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "common.h"
#include "gfx.h"
#include "savefs.h"
#include "ui.h"

int main(int argc, char** argv)
{
    (void)argc; (void)argv;

    if (R_FAILED(romfsInit())) {
        /* romfs is needed for the bundled font; keep running with fallback */
    }
    if (R_FAILED(nifmInitialize(NifmServiceType_User))) { /* network may still work */ }
    if (R_FAILED(socketInitializeDefault())) { /* offline mode still works for local backups */ }
    bool has_ssl = R_SUCCEEDED(sslInitialize(3));
    if (!has_ssl) sh_log("sslInitialize failed");
    bool has_ns = R_SUCCEEDED(nsInitialize());
    if (R_FAILED(accountInitialize(AccountServiceType_Application))) { /* profile list empty */ }

    cfg_load();
    sh_mkdir_p(SH_ROOT);
    sh_mkdir_p(SH_BACKUPS);
    sh_mkdir_p(SH_DOWNLOADS);
    sh_mkdir_p(SH_STAGING);
    sh_mkdir_p(SH_CACHE);

    if (gfx_init() != 0) {
        socketExit();
        nifmExit();
        accountExit();
        romfsExit();
        return 1;
    }

    ui_init();
    ui_run();
    ui_shutdown();
    gfx_exit();

    accountExit();
    if (has_ns) nsExit();
    if (has_ssl) sslExit();
    socketExit();
    nifmExit();
    romfsExit();
    return 0;
}
