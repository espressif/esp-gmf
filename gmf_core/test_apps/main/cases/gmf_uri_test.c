/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdio.h>
#include "unity.h"
#include "esp_gmf_uri_parser.h"

TEST_CASE("URI, Parser test", "[ESP_GMF_URI]")
{
    esp_gmf_uri_t *uri = NULL;

    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("http://username:password@www.example.com:8080/path/to/resource?query=param#fragment", &uri));
    TEST_ASSERT_EQUAL_STRING("http", uri->scheme);
    TEST_ASSERT_EQUAL_STRING("username", uri->username);
    TEST_ASSERT_EQUAL_STRING("password", uri->password);
    TEST_ASSERT_EQUAL_STRING("www.example.com", uri->host);
    TEST_ASSERT_EQUAL_INT(8080, uri->port);
    TEST_ASSERT_EQUAL_STRING("/path/to/resource", uri->path);
    TEST_ASSERT_EQUAL_STRING("query=param", uri->query);
    TEST_ASSERT_EQUAL_STRING("fragment", uri->fragment);
    esp_gmf_uri_free(uri);

    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("http://www.example.com", &uri));
    TEST_ASSERT_EQUAL_STRING("http", uri->scheme);
    TEST_ASSERT_EQUAL_STRING("www.example.com", uri->host);
    TEST_ASSERT_NULL(uri->path);
    TEST_ASSERT_NULL(uri->query);
    TEST_ASSERT_NULL(uri->fragment);
    esp_gmf_uri_free(uri);

    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("http://www.example.com/path/to/resource", &uri));
    TEST_ASSERT_EQUAL_STRING("http", uri->scheme);
    TEST_ASSERT_EQUAL_STRING("www.example.com", uri->host);
    TEST_ASSERT_EQUAL_STRING("/path/to/resource", uri->path);
    TEST_ASSERT_NULL(uri->query);
    TEST_ASSERT_NULL(uri->fragment);
    esp_gmf_uri_free(uri);

    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("http://www.example.com/path?query=param", &uri));
    TEST_ASSERT_EQUAL_STRING("http", uri->scheme);
    TEST_ASSERT_EQUAL_STRING("www.example.com", uri->host);
    TEST_ASSERT_EQUAL_STRING("/path", uri->path);
    TEST_ASSERT_EQUAL_STRING("query=param", uri->query);
    TEST_ASSERT_NULL(uri->fragment);
    esp_gmf_uri_free(uri);

    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("http://www.example.com/path#fragment", &uri));
    TEST_ASSERT_EQUAL_STRING("http", uri->scheme);
    TEST_ASSERT_EQUAL_STRING("www.example.com", uri->host);
    TEST_ASSERT_EQUAL_STRING("/path", uri->path);
    TEST_ASSERT_NULL(uri->query);
    TEST_ASSERT_EQUAL_STRING("fragment", uri->fragment);
    esp_gmf_uri_free(uri);

    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("http://www.example.com/path?query=param#fragment", &uri));
    TEST_ASSERT_EQUAL_STRING("http", uri->scheme);
    TEST_ASSERT_EQUAL_STRING("www.example.com", uri->host);
    TEST_ASSERT_EQUAL_STRING("/path", uri->path);
    TEST_ASSERT_EQUAL_STRING("query=param", uri->query);
    TEST_ASSERT_EQUAL_STRING("fragment", uri->fragment);
    esp_gmf_uri_free(uri);

    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("http://www.example.com:8080", &uri));
    TEST_ASSERT_EQUAL_STRING("http", uri->scheme);
    TEST_ASSERT_EQUAL_STRING("www.example.com", uri->host);
    TEST_ASSERT_EQUAL_INT(8080, uri->port);
    TEST_ASSERT_NULL(uri->path);
    TEST_ASSERT_NULL(uri->query);
    TEST_ASSERT_NULL(uri->fragment);
    esp_gmf_uri_free(uri);

    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("http://username:password@www.example.com", &uri));
    TEST_ASSERT_EQUAL_STRING("http", uri->scheme);
    TEST_ASSERT_EQUAL_STRING("username", uri->username);
    TEST_ASSERT_EQUAL_STRING("password", uri->password);
    TEST_ASSERT_EQUAL_STRING("www.example.com", uri->host);
    esp_gmf_uri_free(uri);

    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("http://username:password@www.example.com:8080/path?query=param#fragment", &uri));
    TEST_ASSERT_EQUAL_STRING("http", uri->scheme);
    TEST_ASSERT_EQUAL_STRING("username", uri->username);
    TEST_ASSERT_EQUAL_STRING("password", uri->password);
    TEST_ASSERT_EQUAL_STRING("www.example.com", uri->host);
    TEST_ASSERT_EQUAL_INT(8080, uri->port);
    TEST_ASSERT_EQUAL_STRING("/path", uri->path);
    TEST_ASSERT_EQUAL_STRING("query=param", uri->query);
    TEST_ASSERT_EQUAL_STRING("fragment", uri->fragment);
    esp_gmf_uri_free(uri);

    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("https://www.secure.com", &uri));
    TEST_ASSERT_EQUAL_STRING("https", uri->scheme);
    TEST_ASSERT_EQUAL_STRING("www.secure.com", uri->host);
    esp_gmf_uri_free(uri);

    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("ftp://ftp.example.com/resource", &uri));
    TEST_ASSERT_EQUAL_STRING("ftp", uri->scheme);
    TEST_ASSERT_EQUAL_STRING("ftp.example.com", uri->host);
    TEST_ASSERT_EQUAL_STRING("/resource", uri->path);
    esp_gmf_uri_free(uri);

    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("http:///test.mp3", &uri));
    TEST_ASSERT_EQUAL_STRING("http", uri->scheme);
    TEST_ASSERT_EQUAL_STRING("", uri->host);
    TEST_ASSERT_EQUAL_STRING("/test.mp3", uri->path);
    esp_gmf_uri_free(uri);

    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("http://test.mp3", &uri));
    TEST_ASSERT_EQUAL_STRING("http", uri->scheme);
    TEST_ASSERT_EQUAL_STRING("test.mp3", uri->host);
    esp_gmf_uri_free(uri);

    TEST_ASSERT_EQUAL(-1, esp_gmf_uri_parse("mailto:user@example.com", &uri));
    TEST_ASSERT_EQUAL(-1, esp_gmf_uri_parse("data:text/plain;base64,SGVsbG8sIFdvcmxkIQ==", &uri));
    TEST_ASSERT_EQUAL(-1, esp_gmf_uri_parse("www.example.com/path", &uri));
    TEST_ASSERT_EQUAL(-1, esp_gmf_uri_parse("", &uri));
    TEST_ASSERT_EQUAL(-1, esp_gmf_uri_parse("data:application//octet-stream;base64,SGVsbG8sIFdvcmxkIQ==", &uri));

    // TEST_ASSERT_EQUAL(-1, esp_gmf_uri_parse("http://www.example.com/path/%E0%A4%A", &uri));
    // TEST_ASSERT_EQUAL(-1, esp_gmf_uri_parse("http://username:pass word@www.exa mple.com:80a0/path/to/resource?key1=&=value2#fragment#anotherfragment", &uri));
    // TEST_ASSERT_EQUAL(-1, esp_gmf_uri_parse("ht@tp://www.example.com", &uri));
    // TEST_ASSERT_EQUAL(-1, esp_gmf_uri_parse("http://www.exa mple.com", &uri));
    // TEST_ASSERT_EQUAL(-1, esp_gmf_uri_parse("http://www.example.com:80a0", &uri));
    // TEST_ASSERT_EQUAL(-1, esp_gmf_uri_parse("http://www.example.com/pa th", &uri));
    // TEST_ASSERT_EQUAL(-1, esp_gmf_uri_parse("http://www.example.com//path/to//resource", &uri));
    // TEST_ASSERT_EQUAL(-1, esp_gmf_uri_parse("http://www.example.com/path#fragment#anotherfragment", &uri));
    // TEST_ASSERT_EQUAL(-1, esp_gmf_uri_parse("http://www.example.com/path?key1=&=value2", &uri));
    // TEST_ASSERT_EQUAL(-1, esp_gmf_uri_parse("http://[2001:db8::1g]:8080/path", &uri));
    // TEST_ASSERT_EQUAL(-1, esp_gmf_uri_parse("http://[2001:db8::1:8080/path", &uri));
}

/* '@' is userinfo only when it falls inside the authority, which ends at the first '/', '?' or '#'. */
TEST_CASE("URI, userinfo only within authority", "[ESP_GMF_URI]")
{
    esp_gmf_uri_t *uri = NULL;

    /* '@' in the path is not userinfo */
    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("http://www.example.com/user@file.mp3", &uri));
    TEST_ASSERT_NULL(uri->userinfo);
    TEST_ASSERT_NULL(uri->username);
    TEST_ASSERT_NULL(uri->password);
    TEST_ASSERT_EQUAL_STRING("www.example.com", uri->host);
    TEST_ASSERT_EQUAL_INT(80, uri->port);
    TEST_ASSERT_EQUAL_STRING("/user@file.mp3", uri->path);
    TEST_ASSERT_NULL(uri->query);
    TEST_ASSERT_NULL(uri->fragment);
    esp_gmf_uri_free(uri);

    /* authority ends at '?'; '@' in the query is not userinfo */
    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("http://www.example.com?user=a@b.com", &uri));
    TEST_ASSERT_NULL(uri->userinfo);
    TEST_ASSERT_NULL(uri->username);
    TEST_ASSERT_NULL(uri->password);
    TEST_ASSERT_EQUAL_STRING("www.example.com", uri->host);
    TEST_ASSERT_NULL(uri->path);
    TEST_ASSERT_EQUAL_STRING("user=a@b.com", uri->query);
    TEST_ASSERT_NULL(uri->fragment);
    esp_gmf_uri_free(uri);

    /* '@' in the query after a path */
    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("http://www.example.com/path?email=a@b.com", &uri));
    TEST_ASSERT_NULL(uri->userinfo);
    TEST_ASSERT_EQUAL_STRING("www.example.com", uri->host);
    TEST_ASSERT_EQUAL_STRING("/path", uri->path);
    TEST_ASSERT_EQUAL_STRING("email=a@b.com", uri->query);
    TEST_ASSERT_NULL(uri->fragment);
    esp_gmf_uri_free(uri);

    /* authority ends at '#'; '@' in the fragment is not userinfo */
    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("http://www.example.com#user@host", &uri));
    TEST_ASSERT_NULL(uri->userinfo);
    TEST_ASSERT_NULL(uri->username);
    TEST_ASSERT_NULL(uri->password);
    TEST_ASSERT_EQUAL_STRING("www.example.com", uri->host);
    TEST_ASSERT_NULL(uri->path);
    TEST_ASSERT_NULL(uri->query);
    TEST_ASSERT_EQUAL_STRING("user@host", uri->fragment);
    esp_gmf_uri_free(uri);

    /* '@' in the fragment after a path */
    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("http://www.example.com/path#user@host", &uri));
    TEST_ASSERT_NULL(uri->userinfo);
    TEST_ASSERT_EQUAL_STRING("www.example.com", uri->host);
    TEST_ASSERT_EQUAL_STRING("/path", uri->path);
    TEST_ASSERT_NULL(uri->query);
    TEST_ASSERT_EQUAL_STRING("user@host", uri->fragment);
    esp_gmf_uri_free(uri);

    /* username only: userinfo has no password separator */
    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("http://username@www.example.com/file.mp3", &uri));
    TEST_ASSERT_EQUAL_STRING("username", uri->userinfo);
    TEST_ASSERT_EQUAL_STRING("username", uri->username);
    TEST_ASSERT_NULL(uri->password);
    TEST_ASSERT_EQUAL_STRING("www.example.com", uri->host);
    TEST_ASSERT_EQUAL_STRING("/file.mp3", uri->path);
    esp_gmf_uri_free(uri);

    /* empty userinfo still counts as present */
    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("http://@www.example.com/file", &uri));
    TEST_ASSERT_EQUAL_STRING("", uri->userinfo);
    TEST_ASSERT_EQUAL_STRING("", uri->username);
    TEST_ASSERT_NULL(uri->password);
    TEST_ASSERT_EQUAL_STRING("www.example.com", uri->host);
    TEST_ASSERT_EQUAL_STRING("/file", uri->path);
    esp_gmf_uri_free(uri);

    /* empty password */
    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("http://user:@host.example/p", &uri));
    TEST_ASSERT_EQUAL_STRING("user:", uri->userinfo);
    TEST_ASSERT_EQUAL_STRING("user", uri->username);
    TEST_ASSERT_EQUAL_STRING("", uri->password);
    TEST_ASSERT_EQUAL_STRING("host.example", uri->host);
    TEST_ASSERT_EQUAL_STRING("/p", uri->path);
    esp_gmf_uri_free(uri);

    /* empty username */
    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("http://:pass@host.example", &uri));
    TEST_ASSERT_EQUAL_STRING(":pass", uri->userinfo);
    TEST_ASSERT_EQUAL_STRING("", uri->username);
    TEST_ASSERT_EQUAL_STRING("pass", uri->password);
    TEST_ASSERT_EQUAL_STRING("host.example", uri->host);
    TEST_ASSERT_NULL(uri->path);
    esp_gmf_uri_free(uri);

    /* userinfo in the authority; later '@' stay in path, query, and fragment */
    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("http://user:pass@www.example.com/a@b?c@d#e@f", &uri));
    TEST_ASSERT_EQUAL_STRING("user:pass", uri->userinfo);
    TEST_ASSERT_EQUAL_STRING("user", uri->username);
    TEST_ASSERT_EQUAL_STRING("pass", uri->password);
    TEST_ASSERT_EQUAL_STRING("www.example.com", uri->host);
    TEST_ASSERT_EQUAL_STRING("/a@b", uri->path);
    TEST_ASSERT_EQUAL_STRING("c@d", uri->query);
    TEST_ASSERT_EQUAL_STRING("e@f", uri->fragment);
    esp_gmf_uri_free(uri);

    /* authority ends at '?' with userinfo and no path */
    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("http://user:secret@host.example?q=1", &uri));
    TEST_ASSERT_EQUAL_STRING("user:secret", uri->userinfo);
    TEST_ASSERT_EQUAL_STRING("user", uri->username);
    TEST_ASSERT_EQUAL_STRING("secret", uri->password);
    TEST_ASSERT_EQUAL_STRING("host.example", uri->host);
    TEST_ASSERT_NULL(uri->path);
    TEST_ASSERT_EQUAL_STRING("q=1", uri->query);
    TEST_ASSERT_NULL(uri->fragment);
    esp_gmf_uri_free(uri);

    /* authority ends at '#' with userinfo; '@' in the fragment is kept */
    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("http://user:secret@host.example#frag@meant", &uri));
    TEST_ASSERT_EQUAL_STRING("user:secret", uri->userinfo);
    TEST_ASSERT_EQUAL_STRING("user", uri->username);
    TEST_ASSERT_EQUAL_STRING("secret", uri->password);
    TEST_ASSERT_EQUAL_STRING("host.example", uri->host);
    TEST_ASSERT_NULL(uri->path);
    TEST_ASSERT_NULL(uri->query);
    TEST_ASSERT_EQUAL_STRING("frag@meant", uri->fragment);
    esp_gmf_uri_free(uri);

    /* only the last '@' in the authority starts the host */
    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("http://user@extra@host.example/path", &uri));
    TEST_ASSERT_EQUAL_STRING("user@extra", uri->userinfo);
    TEST_ASSERT_EQUAL_STRING("user@extra", uri->username);
    TEST_ASSERT_NULL(uri->password);
    TEST_ASSERT_EQUAL_STRING("host.example", uri->host);
    TEST_ASSERT_EQUAL_STRING("/path", uri->path);
    esp_gmf_uri_free(uri);

    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("http://user:p@ss@host.example/path", &uri));
    TEST_ASSERT_EQUAL_STRING("user:p@ss", uri->userinfo);
    TEST_ASSERT_EQUAL_STRING("user", uri->username);
    TEST_ASSERT_EQUAL_STRING("p@ss", uri->password);
    TEST_ASSERT_EQUAL_STRING("host.example", uri->host);
    TEST_ASSERT_EQUAL_STRING("/path", uri->path);
    esp_gmf_uri_free(uri);
}

/* Authority ends at the first '/', '?' or '#'. A '?' after '#' is part of the fragment. */
TEST_CASE("URI, RFC 3986 host boundary", "[ESP_GMF_URI]")
{
    esp_gmf_uri_t *uri = NULL;

    /* "http://h/p#a?b" -> scheme http, host h, path /p, fragment a?b, no query */
    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("http://h/p#a?b", &uri));
    TEST_ASSERT_EQUAL_STRING("http", uri->scheme);
    TEST_ASSERT_NULL(uri->userinfo);
    TEST_ASSERT_NULL(uri->username);
    TEST_ASSERT_NULL(uri->password);
    TEST_ASSERT_EQUAL_STRING("h", uri->host);
    TEST_ASSERT_EQUAL_INT(80, uri->port);
    TEST_ASSERT_EQUAL_STRING("/p", uri->path);
    TEST_ASSERT_NULL(uri->query);
    TEST_ASSERT_EQUAL_STRING("a?b", uri->fragment);
    esp_gmf_uri_free(uri);

    /* "http://h?x=1" -> scheme http, host h, query x=1, no path and no fragment */
    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("http://h?x=1", &uri));
    TEST_ASSERT_EQUAL_STRING("http", uri->scheme);
    TEST_ASSERT_NULL(uri->userinfo);
    TEST_ASSERT_NULL(uri->username);
    TEST_ASSERT_NULL(uri->password);
    TEST_ASSERT_EQUAL_STRING("h", uri->host);
    TEST_ASSERT_EQUAL_INT(80, uri->port);
    TEST_ASSERT_NULL(uri->path);
    TEST_ASSERT_EQUAL_STRING("x=1", uri->query);
    TEST_ASSERT_NULL(uri->fragment);
    esp_gmf_uri_free(uri);
}

/* Omitted port uses the scheme default. An explicit port is kept. Unknown schemes stay 0. */
TEST_CASE("URI, default port by scheme", "[ESP_GMF_URI]")
{
    esp_gmf_uri_t *uri = NULL;

    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("http://www.example.com", &uri));
    TEST_ASSERT_EQUAL_STRING("http", uri->scheme);
    TEST_ASSERT_EQUAL_STRING("www.example.com", uri->host);
    TEST_ASSERT_EQUAL_INT(80, uri->port);
    esp_gmf_uri_free(uri);

    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("https://www.secure.com/index", &uri));
    TEST_ASSERT_EQUAL_STRING("https", uri->scheme);
    TEST_ASSERT_EQUAL_STRING("www.secure.com", uri->host);
    TEST_ASSERT_EQUAL_STRING("/index", uri->path);
    TEST_ASSERT_EQUAL_INT(443, uri->port);
    esp_gmf_uri_free(uri);

    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("ftp://ftp.example.com/resource", &uri));
    TEST_ASSERT_EQUAL_STRING("ftp", uri->scheme);
    TEST_ASSERT_EQUAL_STRING("ftp.example.com", uri->host);
    TEST_ASSERT_EQUAL_STRING("/resource", uri->path);
    TEST_ASSERT_EQUAL_INT(21, uri->port);
    esp_gmf_uri_free(uri);

    /* scheme comparison is case-insensitive */
    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("HTTP://www.example.com/a", &uri));
    TEST_ASSERT_EQUAL_STRING("HTTP", uri->scheme);
    TEST_ASSERT_EQUAL_INT(80, uri->port);
    esp_gmf_uri_free(uri);

    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("HTTPS://www.secure.com", &uri));
    TEST_ASSERT_EQUAL_STRING("HTTPS", uri->scheme);
    TEST_ASSERT_EQUAL_INT(443, uri->port);
    esp_gmf_uri_free(uri);

    /* explicit port overrides the scheme default */
    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("http://www.example.com:8080/path", &uri));
    TEST_ASSERT_EQUAL_STRING("www.example.com", uri->host);
    TEST_ASSERT_EQUAL_INT(8080, uri->port);
    TEST_ASSERT_EQUAL_STRING("/path", uri->path);
    esp_gmf_uri_free(uri);

    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("https://www.secure.com:8443", &uri));
    TEST_ASSERT_EQUAL_INT(8443, uri->port);
    esp_gmf_uri_free(uri);

    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("ftp://ftp.example.com:2121/resource", &uri));
    TEST_ASSERT_EQUAL_INT(2121, uri->port);
    TEST_ASSERT_EQUAL_STRING("/resource", uri->path);
    esp_gmf_uri_free(uri);

    /* unknown schemes keep port 0 */
    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("file:///test.mp3", &uri));
    TEST_ASSERT_EQUAL_STRING("file", uri->scheme);
    TEST_ASSERT_EQUAL_STRING("", uri->host);
    TEST_ASSERT_EQUAL_STRING("/test.mp3", uri->path);
    TEST_ASSERT_EQUAL_INT(0, uri->port);
    esp_gmf_uri_free(uri);

    TEST_ASSERT_EQUAL(0, esp_gmf_uri_parse("custom://host.example/path", &uri));
    TEST_ASSERT_EQUAL_STRING("custom", uri->scheme);
    TEST_ASSERT_EQUAL_STRING("host.example", uri->host);
    TEST_ASSERT_EQUAL_STRING("/path", uri->path);
    TEST_ASSERT_EQUAL_INT(0, uri->port);
    esp_gmf_uri_free(uri);
}
