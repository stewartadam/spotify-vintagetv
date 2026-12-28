// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
#include "release.h"
#include "cJSON.h"
#include <stdlib.h>
#include <string.h>

static unsigned long version_number(const char *v)
{
    if (!v || strncmp(v, "ota-", 4) || v[4] == '0' || strlen(v) > 13
        || strspn(v + 4, "0123456789") != strlen(v + 4))
        return 0;
    return strtoul(v + 4, NULL, 10);
}

static const char *string(const cJSON *obj, const char *name)
{
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(obj, name));
}

bool release_parse(const char *json, const char *running, size_t capacity, Release *out)
{
    cJSON *obj = cJSON_ParseWithOpts(json, NULL, true);
    if (!cJSON_IsObject(obj)) {
        cJSON_Delete(obj);
        return false;
    }
    const char *target = string(obj, "target"), *version = string(obj, "version");
    const char *hash = string(obj, "sha256");
    cJSON *size = cJSON_GetObjectItemCaseSensitive(obj, "size");
    unsigned long current = version_number(running), next = version_number(version);
    bool valid = current && next && target && strcmp(target, RELEASE_TARGET) == 0
        && hash && strlen(hash) == 64 && strspn(hash, "0123456789abcdef") == 64
        && cJSON_IsNumber(size) && size->valueint > 288 && size->valuedouble == size->valueint
        && (size_t)size->valueint <= capacity;
    if (valid) {
        strcpy(out->version, version);
        strcpy(out->sha256, hash);
        out->size = size->valueint;
        out->newer = next > current;
    }
    cJSON_Delete(obj);
    return valid;
}
