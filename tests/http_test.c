#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET Client;
#define CLOSE_CLIENT closesocket
#define BAD_CLIENT INVALID_SOCKET
#else
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int Client;
#define CLOSE_CLIENT close
#define BAD_CLIENT (-1)
#endif

#include "http/http_service.h"
#include "platform/system.h"
#include "test_runtime.h"

#include <string.h>

static void Expect(bool condition, const char *reason)
{
    if (!condition)
    {
        LaiueTestRuntimeWrite("HTTP loopback failure: ");
        LaiueTestRuntimeWrite(reason);
        LaiueTestRuntimeWrite("\n");
        LaiueTestRuntimeExit(1);
    }
}

static Client Connect(const LaiueHttpServer *server)
{
    Client client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in local = {0};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    local.sin_port = htons(LaiueHttpPort(server));
    Expect(client != BAD_CLIENT &&
               connect(client, (const struct sockaddr *)&local, (int)sizeof(local)) == 0,
           "connect");
    return client;
}

static uint32_t Length(const char *text)
{
    uint32_t n = 0u;
    while (text[n])
        ++n;
    return n;
}

static bool Same(const char *value, const char *expected)
{
    return value != NULL && Length(value) == Length(expected) &&
           memcmp(value, expected, Length(expected)) == 0;
}

static void WriteBytes(Client client, const char *data, uint32_t n)
{
    while (n > 0u)
    {
#if defined(_WIN32)
        const int sent = send(client, data, (int)n, 0);
#else
        const ssize_t sent = send(client, data, n, 0);
#endif
        Expect(sent > 0, "send");
        data += sent;
        n -= (uint32_t)sent;
    }
}

/* Substitute the OS-selected port without a formatted I/O dependency. */
static void Write(Client client, const LaiueHttpServer *server, const char *text)
{
    char message[1024];
    uint32_t length = 0u;
    while (*text)
    {
        Expect(length < sizeof(message) - 5u, "test message too long");
        if (*text == '@')
        {
            uint32_t port = LaiueHttpPort(server);
            uint32_t divisor = 10000u;
            while (divisor > port)
                divisor /= 10u;
            while (divisor)
            {
                message[length++] = (char)('0' + port / divisor);
                port %= divisor;
                divisor /= 10u;
            }
        }
        else
            message[length++] = *text;
        ++text;
    }
    WriteBytes(client, message, length);
}

static LaiueHttpRequest Await(LaiueHttpServer *server, uint32_t expected)
{
    const uint64_t start = PlatformMonotonicMilliseconds();
    LaiueHttpRequest request;
    uint32_t result;
    do
    {
        result = LaiueHttpPoll(server, &request);
        Expect(PlatformMonotonicMilliseconds() - start < 5000u, "poll deadline");
        if (result == LAIUE_HTTP_PENDING)
            PlatformSleepMilliseconds(1u);
    } while (result == LAIUE_HTTP_PENDING);
    Expect(result == expected, "poll result");
    return request;
}

static bool Contains(const char *data, uint32_t size, const char *fragment)
{
    const uint32_t n = Length(fragment);
    for (uint32_t i = 0u; i + n <= size; ++i)
        if (memcmp(data + i, fragment, n) == 0)
            return true;
    return false;
}

static void CheckReply(Client client, const char *code, const char *mime, const char *body,
                       uint32_t size, bool strict)
{
    char data[1024];
    uint32_t n = 0u;
    for (;;)
    {
        Expect(n < sizeof(data), "response too large");
#if defined(_WIN32)
        const int received = recv(client, data + n, (int)sizeof(data) - (int)n, 0);
#else
        const ssize_t received = recv(client, data + n, sizeof(data) - n, 0);
#endif
        Expect(received >= 0, "receive");
        if (!received)
            break;
        n += (uint32_t)received;
    }
    Expect(Contains(data, n, code) && Contains(data, n, mime) &&
               Contains(data, n, "Cache-Control: no-store\r\n") &&
               Contains(data, n, "X-Content-Type-Options: nosniff\r\n") &&
               Contains(data, n, "Connection: close\r\n") && !Contains(data, n, "Access-Control-"),
           "response policy");
    if (strict)
        Expect(Contains(data, n,
                        "\r\nContent-Security-Policy: default-src 'self'; "
                        "frame-ancestors 'none'; base-uri 'none'; form-action 'none'\r\n") &&
                   Contains(data, n, "\r\nReferrer-Policy: no-referrer\r\n"),
               "strict browser policy");
    else
        Expect(!Contains(data, n, "\r\nContent-Security-Policy:") &&
                   !Contains(data, n, "\r\nReferrer-Policy:"),
               "legacy response profile");
    Expect(n >= size + 4u && memcmp(data + n - size - 4u, "\r\n\r\n", 4u) == 0 &&
               (!size || memcmp(data + n - size, body, size) == 0),
           "body bytes");
    CLOSE_CLIENT(client);
}

static void Reject(LaiueHttpServer *server, const char *text, const char *code)
{
    Client client = Connect(server);
    Write(client, server, text);
    (void)Await(server, LAIUE_HTTP_REJECTED);
    CheckReply(client, code, "Content-Length: 0\r\n", NULL, 0u, false);
}

#define HOST "Host: 127.0.0.1:@\r\n"
#define GET "GET /a?q=1 HTTP/1.1\r\n" HOST
#define POST "POST /binary HTTP/1.1\r\n" HOST
#define ORIGIN "Origin: http://127.0.0.1:@\r\n"

static void TestPool(const LaiueHttpServiceV1 *api)
{
    Expect(api->openPool && !api->openPool(0, 0u, 100u, 0u, 0u) &&
               !api->openPool(0, 0u, 100u, LAIUE_HTTP_MAX_CLIENTS + 1u, 0u) &&
               !api->openPool(0, LAIUE_HTTP_MAX_BODY_BYTES / 2u + 1u, 100u, 2u, 0u) &&
               !api->openPool(0, UINT32_MAX, 100u, 2u, 0u) &&
               !api->openPool(0, 0u, 100u, 1u, LAIUE_HTTP_STRICT_BROWSER | 2u),
           "pool limits and unknown flags");
    LaiueHttpServer *server = LaiueHttpOpenPool(
        0, LAIUE_HTTP_MAX_BODY_BYTES / LAIUE_HTTP_MAX_CLIENTS, 100u, LAIUE_HTTP_MAX_CLIENTS, 0u);
    Expect(server != NULL, "inclusive pool limits");
    api->close(server);

    server = api->openPool(0, 4u, 1000u, 2u, LAIUE_HTTP_STRICT_BROWSER);
    Expect(server != NULL, "two-slot pool");
    LaiueHttpRequest request;
    Client a = Connect(server);
    Write(a, server, "G");
    Expect(api->poll(server, &request) == LAIUE_HTTP_PENDING, "first partial client");
    Client b = Connect(server);
    Write(b, server, "P");
    Expect(api->poll(server, &request) == LAIUE_HTTP_PENDING, "second partial client");
    (void)Await(server, LAIUE_HTTP_TIMEOUT);
    (void)Await(server, LAIUE_HTTP_TIMEOUT);
    CLOSE_CLIENT(a);
    CLOSE_CLIENT(b);

    /* Reuse both expired slots. Completing the slower request must never
     * replace a request still borrowed by the application. */
    a = Connect(server);
    Write(a, server, "G");
    Expect(api->poll(server, &request) == LAIUE_HTTP_PENDING, "reused partial slot");
    b = Connect(server);
    Write(b, server, GET "X-Lab-Token: fast\r\n\r\n");
    request = Await(server, LAIUE_HTTP_REQUEST);
    Expect(Same(request.target, "/a?q=1") && Same(api->header(server, "X-Lab-Token"), "fast"),
           "second client bypasses incomplete first header");
    Write(a, server, "ET /slow HTTP/1.1\r\n" HOST "X-Lab-Token: slow\r\n\r\n");
    LaiueHttpRequest held;
    for (unsigned i = 0u; i < 3u; ++i)
        Expect(api->poll(server, &held) == LAIUE_HTTP_REQUEST && held.target == request.target &&
                   Same(request.target, "/a?q=1") &&
                   Same(api->header(server, "X-Lab-Token"), "fast"),
               "borrowed request held until reply");
    Expect(api->replyTyped(server, 200u, LAIUE_HTTP_HTML, "OK", 2u), "pool HTML reply");
    (void)Await(server, LAIUE_HTTP_SENT);
    CheckReply(b, "HTTP/1.1 200 ", "text/html; charset=utf-8", "OK", 2u, true);

    request = Await(server, LAIUE_HTTP_REQUEST);
    Expect(Same(request.target, "/slow") && Same(api->header(server, "X-Lab-Token"), "slow"),
           "slow client retained its partial header");
    b = Connect(server);
    Write(b, server, POST "Content-Length: 2\r\n\r\nxy");
    Expect(api->poll(server, &held) == LAIUE_HTTP_REQUEST && held.target == request.target &&
               Same(held.target, "/slow") && Same(api->header(server, "X-Lab-Token"), "slow"),
           "borrowed request held until cancellation");
    api->cancel(server);
    CLOSE_CLIENT(a);
    request = Await(server, LAIUE_HTTP_REQUEST);
    Expect(request.method == LAIUE_HTTP_POST && request.size == 2u &&
               !memcmp(request.body, "xy", 2u) && !api->header(server, "X-Lab-Token"),
           "cancellation releases only the current request");
    Expect(api->reply(server, 200u, request.body, request.size), "pool binary reply");
    (void)Await(server, LAIUE_HTTP_SENT);
    CheckReply(b, "HTTP/1.1 200 ", "application/octet-stream", "xy", 2u, true);
    api->close(server);
}

/* Exercise the configured maximum, not just a two-client pool. Every
 * incomplete exchange must expire and every slot must then accept a fresh
 * request without retaining headers or body from the previous occupant. */
static void TestPoolSaturation(const LaiueHttpServiceV1 *api)
{
    LaiueHttpServer *server =
        api->openPool(0, 4u, 2000u, LAIUE_HTTP_MAX_CLIENTS, 0u);
    Expect(server != NULL, "maximum client pool");
    Client clients[LAIUE_HTTP_MAX_CLIENTS];
    LaiueHttpRequest request;
    for (uint32_t i = 0u; i < LAIUE_HTTP_MAX_CLIENTS; ++i)
    {
        clients[i] = Connect(server);
        if (i % 2u)
            Write(clients[i], server, POST "Authorization: Bearer fixture\r\n"
                                           "Content-Length: 4\r\n\r\nab");
        else
            Write(clients[i], server, GET "X-Lab-Token: unfinished");
        Expect(api->poll(server, &request) == LAIUE_HTTP_PENDING,
               "partial exchange at maximum capacity");
    }
    for (uint32_t i = 0u; i < LAIUE_HTTP_MAX_CLIENTS; ++i)
    {
        request = Await(server, LAIUE_HTTP_TIMEOUT);
        Expect(!request.method && !request.target && !request.body && !request.size &&
                   !api->header(server, "Authorization"),
               "expired slot exposes no request");
    }
    for (uint32_t i = 0u; i < LAIUE_HTTP_MAX_CLIENTS; ++i)
        CLOSE_CLIENT(clients[i]);
    Expect(api->poll(server, &request) == LAIUE_HTTP_PENDING,
           "no additional completion after pool expires");

    for (uint32_t i = 0u; i < LAIUE_HTTP_MAX_CLIENTS; ++i)
    {
        Client client = Connect(server);
        Write(client, server, POST "Content-Length: 4\r\n\r\nwxyz");
        request = Await(server, LAIUE_HTTP_REQUEST);
        Expect(request.method == LAIUE_HTTP_POST && Same(request.target, "/binary") &&
                   request.size == 4u && !memcmp(request.body, "wxyz", 4u) &&
                   !api->header(server, "Authorization") && !api->header(server, "X-Lab-Token"),
               "reclaimed slot contains only the fresh request");
        Expect(api->reply(server, 200u, request.body, request.size), "reclaimed slot reply");
        (void)Await(server, LAIUE_HTTP_SENT);
        CheckReply(client, "HTTP/1.1 200 ", "Content-Length: 4\r\n", "wxyz", 4u, false);
    }
    api->close(server);
}

/* White-box lifetime check: slot storage stays allocated until close(), even
 * though the request pointers are no longer part of the public API after
 * completion. Check the actual storage before any slot reuse, never rely on
 * stale borrowed pointers in application code. */
static void ExpectWiped(const void *data, uint32_t size)
{
    const uint8_t *bytes = data;
    for (uint32_t i = 0u; i < size; ++i)
        Expect(bytes[i] == 0u, "completed HTTP exchange retained sensitive bytes");
}

static void TestWipe(const LaiueHttpServiceV1 *api)
{
    LaiueHttpServer *server = api->open(0u, 1024u, 100u);
    Expect(server != NULL, "wipe server");
    char secret[512];
    memset(secret, 0x5a, sizeof(secret));
    for (uint32_t ending = 0u; ending < 4u; ++ending)
    {
        Client client = Connect(server);
        Write(client, server, POST "Authorization: Bearer test-secret\r\n"
                                    "Content-Length: 512\r\n\r\n");
        WriteBytes(client, secret, sizeof(secret));
        LaiueHttpRequest request = Await(server, LAIUE_HTTP_REQUEST);
        const char *token = api->header(server, "Authorization");
        const uint8_t *body = request.body;
        Expect(Same(token, "Bearer test-secret") && request.size == sizeof(secret) &&
                   !memcmp(body, secret, sizeof(secret)), "wipe fixture received");
        if (ending == 0u)
        {
            Expect(api->reply(server, 204u, NULL, 0u), "short response");
            (void)Await(server, LAIUE_HTTP_SENT);
        }
        else if (ending == 1u)
            api->cancel(server);
        else if (ending == 2u)
        {
            const uint64_t received = PlatformMonotonicMilliseconds();
            while (PlatformMonotonicMilliseconds() - received < 100u)
                PlatformSleepMilliseconds(1u);
            (void)Await(server, LAIUE_HTTP_TIMEOUT);
        }
        else
        {
            char response[1024];
            memset(response, 0x6b, sizeof(response));
            Expect(api->reply(server, 200u, response, sizeof(response)), "long response");
            (void)Await(server, LAIUE_HTTP_SENT);
            /* Response extends past the original request's high-water mark. */
            ExpectWiped(body + sizeof(secret), 256u);
        }
        ExpectWiped(token, Length("Bearer test-secret"));
        ExpectWiped(body, sizeof(secret));
        CLOSE_CLIENT(client);
    }
    api->close(server);
}

LAIUE_TEST_ENTRY(HttpTestEntryPoint)
{
    const LaiueHttpServiceV1 *api = LaiueHttpGetStaticServiceV1();
    Expect(api && api->abiVersion == 1u && api->structSize == sizeof(*api) &&
               LaiueHttpGetStaticModuleApiV1() != NULL,
           "service ABI");
    Expect(!api->open(0, 0, 0) && !api->open(0, LAIUE_HTTP_MAX_BODY_BYTES + 1u, 50u) &&
               !api->open(0, 0, LAIUE_HTTP_MAX_TIMEOUT_MS + 1u),
           "limits");
    LaiueHttpServer *server = api->open(0u, 4u, 3000u);
    Expect(server && api->port(server) && !api->open(api->port(server), 4u, 100u),
           "exclusive port");
    LaiueHttpRequest request;
    Expect(api->poll(server, &request) == LAIUE_HTTP_PENDING, "idle");
    Client client = Connect(server);
    Write(client, server,
          POST ORIGIN "Content-Type: application/octet-stream\r\n"
                      "X-Lab-Token:\t sample  \r\nContent-Length: 4\r\n\r");
    Expect(api->poll(server, &request) == LAIUE_HTTP_PENDING, "split delimiter");
    const char binary[] = {'A', 0, 'B', '\xFF'};
    WriteBytes(client, "\nA", 2u);
    Expect(api->poll(server, &request) == LAIUE_HTTP_PENDING, "split body");
    WriteBytes(client, binary + 1, 3u);
    request = Await(server, LAIUE_HTTP_REQUEST);
    Expect(request.method == LAIUE_HTTP_POST && Same(request.target, "/binary") &&
               request.size == sizeof(binary) && !memcmp(request.body, binary, sizeof(binary)),
           "binary POST");
    Expect(Same(api->header(server, "X-lAb-ToKen"), "sample") &&
               Same(api->header(server, "CONTENT-type"), "application/octet-stream") &&
               api->header(server, "host") && api->header(server, "Origin") &&
               !api->header(server, "absent"),
           "header lookup");
    Expect(!api->reply(server, 200u, binary, 5u) && !api->reply(server, 204u, binary, 4u) &&
               !api->replyTyped(server, 200u, 99u, binary, 4u),
           "invalid reply");
    Expect(api->reply(server, 200u, request.body, request.size) && !api->header(server, "Host") &&
               !api->reply(server, 200u, NULL, 0u),
           "echo");
    (void)Await(server, LAIUE_HTTP_SENT);
    CheckReply(client, "HTTP/1.1 200 ", "Content-Length: 4\r\n", binary, 4u, false);

    Reject(server, "GET / HTTP/1.1\r\nHost: localhost:@\r\n\r\n", "400");
    Reject(server, "GET / HTTP/1.1\r\n\r\n", "400");
    Reject(server, GET HOST "\r\n", "400");
    Reject(server, GET ORIGIN ORIGIN "\r\n", "400");
    Reject(server, GET "Origin: https://example.invalid\r\n\r\n", "403");
    Reject(server, GET "Sec-Fetch-Site: cross-site\r\n\r\n", "403");
    Reject(server, GET "X-Lab-Token: a\r\nx-lab-token: b\r\n\r\n", "400");
    Reject(server, GET "Content-Type: a\r\nCONTENT-TYPE: b\r\n\r\n", "400");
    Reject(server, GET "X-Forwarded-Host: remote\r\n\r\n", "400");
    Reject(server, POST "Content-Length: 0\r\nContent-Length: 0\r\n\r\n", "400");
    Reject(server, POST "Transfer-Encoding: chunked\r\n\r\n", "400");
    Reject(server, POST "Content-Length: 4294967296000\r\n\r\n", "413");
    Reject(server, POST "\r\n", "411");
    Reject(server, "GET http://127.0.0.1:@/ HTTP/1.1\r\n" HOST "\r\n", "400");
    client = Connect(server);
    static char oversized[LAIUE_HTTP_HEADER_BYTES];
    memset(oversized, 'X', sizeof(oversized));
    WriteBytes(client, oversized, sizeof(oversized));
    (void)Await(server, LAIUE_HTTP_REJECTED);
    CheckReply(client, "431", "Content-Length: 0\r\n", NULL, 0u, false);

    client = Connect(server);
    Write(client, server, POST "Content-Length: 2\r\n\r\n");
    Expect(api->poll(server, &request) == LAIUE_HTTP_PENDING, "partial POST");
    api->cancel(server);
    api->cancel(server);
    CLOSE_CLIENT(client);
    static const char *const types[] = {"", "text/html", "text/css", "text/javascript",
                                        "application/json"};
    for (uint32_t type = LAIUE_HTTP_HTML; type <= LAIUE_HTTP_JSON; ++type)
    {
        client = Connect(server);
        Write(client, server, GET "Accept: */*\r\n\r\n");
        request = Await(server, LAIUE_HTTP_REQUEST);
        Expect(request.method == LAIUE_HTTP_GET && Same(request.target, "/a?q=1") &&
                   !request.size && !request.body && !api->header(server, "x-lab-token"),
               "GET");
        Expect(api->replyTyped(server, 200u, type, "{}", 2u), "typed response");
        (void)Await(server, LAIUE_HTTP_SENT);
        CheckReply(client, types[type], "; charset=utf-8\r\n", "{}", 2u, false);
    }
    api->close(server);
    const uint32_t timeout = 50u;
    server = api->open(0, 0u, timeout);
    Expect(server != NULL, "timer server");
    client = Connect(server);
    Write(client, server, "G");
    (void)Await(server, LAIUE_HTTP_TIMEOUT);
    CLOSE_CLIENT(client);
    client = Connect(server);
    Write(client, server, GET "\r\n");
    (void)Await(server, LAIUE_HTTP_REQUEST);
    /* Sleep may return before the coarse deadline clock advances enough. */
    const uint64_t received = PlatformMonotonicMilliseconds();
    while (PlatformMonotonicMilliseconds() - received < timeout)
        PlatformSleepMilliseconds(1u);
    Expect(!api->reply(server, 200u, NULL, 0u), "expired response");
    (void)Await(server, LAIUE_HTTP_TIMEOUT);
    CLOSE_CLIENT(client);
    client = Connect(server);
    Write(client, server, GET "\r\n");
    (void)Await(server, LAIUE_HTTP_REQUEST);
    api->close(server);
    CLOSE_CLIENT(client);
    TestPool(api);
    TestPoolSaturation(api);
    TestWipe(api);
    LAIUE_TEST_SUCCESS();
}
