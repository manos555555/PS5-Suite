// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
// The engine's "connect through PSN" path is not used here (the console is
// talking to itself), so its entry points only need to exist for the linker.
// rphost.sh writes the list into holepunch_names.h from what stays unresolved.
#include <stdlib.h>

void stub_hit(const char *name);
#define STUB(name) void name(void) { stub_hit(#name); abort(); }
#include "holepunch_names.h"

// called once when the engine starts; it only prepares certificate help for PSN
int chiaki_aia_init(void) { return 0; }
void chiaki_aia_fini(void) {}
