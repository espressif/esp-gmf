/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "esp_gmf_uri_parser.h"

static int uri_scheme_default_port(const char *scheme)
{
    if (scheme == NULL) {
        return 0;
    }
    if (strcasecmp(scheme, "http") == 0) {
        return 80;
    }
    if (strcasecmp(scheme, "https") == 0) {
        return 443;
    }
    if (strcasecmp(scheme, "ftp") == 0) {
        return 21;
    }
    return 0;
}

void esp_gmf_uri_free(esp_gmf_uri_t *uri)
{
    if (uri->scheme) {
        free(uri->scheme);
    }
    if (uri->userinfo) {
        free(uri->userinfo);
    }
    if (uri->username) {
        free(uri->username);
    }
    if (uri->password) {
        free(uri->password);
    }
    if (uri->host) {
        free(uri->host);
    }
    if (uri->path) {
        free(uri->path);
    }
    if (uri->query) {
        free(uri->query);
    }
    if (uri->fragment) {
        free(uri->fragment);
    }
    free(uri);
}

int esp_gmf_uri_parse(const char *uri_str, esp_gmf_uri_t **uri_out)
{
    if (!uri_str || !uri_out) {
        printf("Invalid parameters, str:%p, out:%p\r\n", uri_str, uri_out);
        return -1;
    }
    const size_t len = strlen(uri_str);
    if (len == 0) {
        return -1;
    }

    esp_gmf_uri_t *uri = calloc(1, sizeof(esp_gmf_uri_t));
    if (!uri) {
        return -1;
    }

    const char *curr = uri_str;

    // Parsing scheme
    const char *scheme_end = strstr(curr, "://");
    if (!scheme_end) {
        esp_gmf_uri_free(uri);
        return -1;
    }
    size_t scheme_len = scheme_end - curr;
    uri->scheme = strndup(curr, scheme_len);
    if (!uri->scheme) {
        goto _uri_parse_fail;
    }
    curr = scheme_end + 3;  // Move past "://"

    // Parsing userinfo (if present), only within the authority which ends at the first '/', '?' or '#'
    const size_t authority_len = strcspn(curr, "/?#");
    const char *host_start = NULL;
    for (size_t i = authority_len; i > 0; i--) {
        if (curr[i - 1] == '@') {
            host_start = curr + i - 1;
            break;
        }
    }
    if (host_start) {
        size_t userinfo_len = host_start - curr;
        uri->userinfo = strndup(curr, userinfo_len);
        if (!uri->userinfo) {
            goto _uri_parse_fail;
        }
        curr = host_start + 1;

        // Split userinfo into username and password
        const char *password_sep = strchr(uri->userinfo, ':');
        if (password_sep) {
            size_t username_len = password_sep - uri->userinfo;
            uri->username = strndup(uri->userinfo, username_len);
            uri->password = strndup(password_sep + 1, userinfo_len - username_len - 1);
            if (!uri->username || !uri->password) {
                goto _uri_parse_fail;
            }
        } else {
            uri->username = strdup(uri->userinfo);
            if (!uri->username) {
                goto _uri_parse_fail;
            }
        }
    }
    // Parsing host, the authority ends at the first '/', '?' or '#'
    const char *host_end = curr + strcspn(curr, "/?#");
    const char *port_start = (const char *)memchr(curr, ':', host_end - curr);

    if (port_start) {
        uri->host = strndup(curr, port_start - curr);
        uri->port = ((port_start + 1) < host_end) ? atoi(port_start + 1) : uri_scheme_default_port(uri->scheme);
    } else {
        uri->host = strndup(curr, host_end - curr);
        uri->port = uri_scheme_default_port(uri->scheme);
    }
    if (!uri->host) {
        goto _uri_parse_fail;
    }
    curr = host_end;
    // The fragment starts at the first '#', the query at the first '?' before the fragment
    const char *fragment_start = strchr(curr, '#');
    const char *query_end = fragment_start ? fragment_start : curr + strlen(curr);
    const char *query_start = (const char *)memchr(curr, '?', query_end - curr);
    // Parsing path
    if (*curr == '/') {
        const char *path_end = query_start ? query_start : query_end;
        uri->path = strndup(curr, path_end - curr);
        if (!uri->path) {
            goto _uri_parse_fail;
        }
    }
    // Parsing query
    if (query_start) {
        uri->query = strndup(query_start + 1, query_end - query_start - 1);
        if (!uri->query) {
            goto _uri_parse_fail;
        }
    }
    // Parsing fragment
    if (fragment_start) {
        uri->fragment = strdup(fragment_start + 1);
        if (!uri->fragment) {
            goto _uri_parse_fail;
        }
    }
    *uri_out = uri;
    return 0;

_uri_parse_fail:
    esp_gmf_uri_free(uri);
    return -1;
}
