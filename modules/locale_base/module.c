/* SPDX-License-Identifier: GPL-3.0-only
 * Minimal Fenestra Z8 C3.11 frontend for standalone stock shared.locale base.
 */
#include "fenestra_sdk.h"

int fenestra_module_entry(const FxModuleServices *base) {
    if (!base || base->bytes != sizeof(FxServiceModule)) return 1;
    const FxServiceModule *api = (const FxServiceModule *)base;
    if (api->service_abi != FX_SERVICE_ABI) return 2;
    return 0;
}