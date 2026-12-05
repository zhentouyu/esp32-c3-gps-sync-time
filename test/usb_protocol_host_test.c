/**
 * @file usb_protocol_host_test.c
 * @brief usb_protocol.c 的主机单测：帧匹配、重同步、19 字节小端响应。
 *
 * 编译/运行：
 *   gcc -std=c11 -Wall -Wextra -Werror -Imain test/usb_protocol_host_test.c \
 *       main/usb_protocol.c -o /tmp/usb_protocol_test && /tmp/usb_protocol_test
 */

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "usb_protocol.h"

static int g_pass;
static int g_fail;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (cond) {                                                          \
            g_pass++;                                                        \
            printf("PASS  %s\n", #cond);                                    \
        } else {                                                             \
            g_fail++;                                                        \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
        }                                                                    \
    } while (0)

static bool feed_all(usb_request_t *r, const uint8_t *bytes, size_t n)
{
    bool hit = false;
    for (size_t i = 0; i < n; i++) {
        /* 一次请求只应命中一次；夹在中间的第二个合法帧也应当被识别，
         * 这里用 |= 记录，便于测试“连续两个请求”。 */
        if (usb_request_feed(r, bytes[i])) {
            hit = true;
        }
    }
    return hit;
}

static void test_exact_request(void)
{
    usb_request_t r;
    usb_request_reset(&r);
    const uint8_t req[] = {0xAA, 0x55, 0x00, 0x01};

    CHECK(!usb_request_feed(&r, req[0]));
    CHECK(!usb_request_feed(&r, req[1]));
    CHECK(!usb_request_feed(&r, req[2]));
    CHECK(usb_request_feed(&r, req[3]));
    CHECK(r.len == 0);   /* 命中后自动复位，准备下一帧 */
}

static void test_noise_resync(void)
{
    usb_request_t r;
    usb_request_reset(&r);

    const uint8_t noisy[] = {
        0x00, 0xAA, 0xFF, 0x55, 0xAA, 0xAA, 0x55, 0x00, 0x01,
    };
    CHECK(feed_all(&r, noisy, sizeof(noisy)));
    CHECK(r.len == 0);
}

static void test_partial_magic_prefix(void)
{
    usb_request_t r;
    usb_request_reset(&r);

    /* AA 55 00 00 01：前 4 字节不是请求，重同步后从第 2 个 AA?
     * 这里没有第二个 AA，正确行为是不命中。 */
    const uint8_t bad[] = {0xAA, 0x55, 0x00, 0x00, 0x01};
    CHECK(!feed_all(&r, bad, sizeof(bad)));

    /* 紧跟着一个完整请求应能命中。 */
    const uint8_t good[] = {0xAA, 0x55, 0x00, 0x01};
    CHECK(feed_all(&r, good, sizeof(good)));
}

static void test_wrong_magic_bytes(void)
{
    usb_request_t r;
    usb_request_reset(&r);

    const uint8_t bad0[] = {0xAB, 0x55, 0x00, 0x01};
    CHECK(!feed_all(&r, bad0, sizeof(bad0)));

    usb_request_reset(&r);
    const uint8_t bad1[] = {0xAA, 0x56, 0x00, 0x01};
    CHECK(!feed_all(&r, bad1, sizeof(bad1)));

    usb_request_reset(&r);
    const uint8_t bad2[] = {0xAA, 0x55, 0x02, 0x01};
    CHECK(!feed_all(&r, bad2, sizeof(bad2)));

    usb_request_reset(&r);
    const uint8_t bad3[] = {0xAA, 0x55, 0x00, 0x02};
    CHECK(!feed_all(&r, bad3, sizeof(bad3)));
}

static void test_two_requests_in_one_stream(void)
{
    usb_request_t r;
    usb_request_reset(&r);

    const uint8_t two[] = {
        0xAA, 0x55, 0x00, 0x01,
        0xAA, 0x55, 0x00, 0x01,
    };
    CHECK(feed_all(&r, two, sizeof(two)));
    CHECK(r.len == 0);
}

static void test_response_layout(void)
{
    uint8_t out[USB_RESP_LEN];
    const int64_t t2 = 0x0102030405060708LL;
    const int64_t t3 = 0x1112131415161718LL;

    CHECK(usb_protocol_build_response(out, sizeof(out), 0x00, t2, t3) == USB_RESP_LEN);
    CHECK(out[0] == 0xAA);
    CHECK(out[1] == 0x55);
    CHECK(out[2] == 0x00);

    /* 小端：低字节在前 */
    CHECK(out[3] == 0x08);
    CHECK(out[4] == 0x07);
    CHECK(out[5] == 0x06);
    CHECK(out[6] == 0x05);
    CHECK(out[7] == 0x04);
    CHECK(out[8] == 0x03);
    CHECK(out[9] == 0x02);
    CHECK(out[10] == 0x01);

    CHECK(out[11] == 0x18);
    CHECK(out[18] == 0x11);
}

static void test_response_roundtrip(void)
{
    uint8_t out[USB_RESP_LEN];
    usb_response_t parsed;

    const int64_t cases[][2] = {
        {0, 0},
        {1, 2},
        {-1, -2},
        {1796462031123456LL, 1796462031123999LL},
        {INT64_MAX, INT64_MIN},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        CHECK(usb_protocol_build_response(out, sizeof(out), (uint8_t)(0x00 + i),
                                          cases[i][0], cases[i][1]) == USB_RESP_LEN);
        CHECK(usb_protocol_parse_response(out, sizeof(out), &parsed));
        CHECK(parsed.state == (uint8_t)(0x00 + i));
        CHECK(parsed.t2_us == cases[i][0]);
        CHECK(parsed.t3_us == cases[i][1]);
    }
}

static void test_response_bad_input(void)
{
    uint8_t out[USB_RESP_LEN];
    usb_response_t parsed;

    CHECK(usb_protocol_build_response(NULL, sizeof(out), 0, 0, 0) == 0);
    CHECK(usb_protocol_build_response(out, USB_RESP_LEN - 1, 0, 0, 0) == 0);
    CHECK(usb_protocol_build_response(out, sizeof(out), 0, 0, 0) == USB_RESP_LEN);

    CHECK(!usb_protocol_parse_response(out, USB_RESP_LEN - 1, &parsed));
    CHECK(!usb_protocol_parse_response(out, USB_RESP_LEN + 1, &parsed));
    CHECK(!usb_protocol_parse_response(NULL, USB_RESP_LEN, &parsed));
    CHECK(!usb_protocol_parse_response(out, USB_RESP_LEN, NULL));

    out[0] = 0xAB;
    CHECK(!usb_protocol_parse_response(out, USB_RESP_LEN, &parsed));
    out[0] = 0xAA;
    out[1] = 0x56;
    CHECK(!usb_protocol_parse_response(out, USB_RESP_LEN, &parsed));
}

static void test_reset_clears_state(void)
{
    usb_request_t r;
    usb_request_reset(&r);

    CHECK(!usb_request_feed(&r, 0xAA));
    CHECK(!usb_request_feed(&r, 0x55));
    CHECK(r.len == 2);

    usb_request_reset(&r);
    CHECK(r.len == 0);

    /* 复位后不应把旧的半帧拼进来 */
    CHECK(!usb_request_feed(&r, 0x00));
    CHECK(!usb_request_feed(&r, 0x01));
}

int main(void)
{
    test_exact_request();
    test_noise_resync();
    test_partial_magic_prefix();
    test_wrong_magic_bytes();
    test_two_requests_in_one_stream();
    test_response_layout();
    test_response_roundtrip();
    test_response_bad_input();
    test_reset_clears_state();

    printf("usb_protocol: %d PASS, %d FAIL\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
