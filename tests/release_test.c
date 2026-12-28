// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
#include "release.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define HASH "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
#define EXAMPLE(version) "{\"target\":\"" RELEASE_TARGET "\",\"version\":\"" version "\",\"size\":900000,\"sha256\":\"" HASH "\"}"

int main(void)
{
    char json[768] = {0};
    Release r;
    size_t n = fread(json, 1, sizeof json, stdin);
    assert(n && n < sizeof json);
    assert(release_parse(json, "ota-1", 0x1f0000, &r) && r.newer);
    char version[16];
    strcpy(version, r.version);
    assert(release_parse(json, version, r.size, &r) && !r.newer);
    assert(!release_parse(json, version, r.size - 1, &r));
    assert(!release_parse("{}", version, r.size, &r));
    *strstr(json, r.sha256) = 'x';
    assert(!release_parse(json, version, 0x1f0000, &r));
    assert(release_parse(EXAMPLE("ota-10"), "ota-9", 0x1f0000, &r) && r.newer);
    assert(release_parse(EXAMPLE("ota-9"), "ota-10", 0x1f0000, &r) && !r.newer);
    assert(!release_parse(EXAMPLE("ota-01"), "ota-1", 0x1f0000, &r));
    assert(!release_parse(EXAMPLE("ota-3.bin"), "ota-1", 0x1f0000, &r));
    char wrong[] = EXAMPLE("ota-3");
    *strstr(wrong, RELEASE_TARGET) = 'x';
    assert(!release_parse(wrong, "ota-1", 0x1f0000, &r));
    puts("Release checks passed");
}
