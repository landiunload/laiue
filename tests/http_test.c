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
                       uint32_t size)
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
    CheckReply(client, code, "Content-Length: 0\r\n", NULL, 0u);
}

#define HOST "Host: 127.0.0.1:@\r\n"
#define GET "GET /a?q=1 HTTP/1.1\r\n" HOST
#define POST "POST /binary HTTP/1.1\r\n" HOST
#define ORIGIN "Origin: http://127.0.0.1:@\r\n"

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
    CheckReply(client, "HTTP/1.1 200 ", "Content-Length: 4\r\n", binary, 4u);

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
    CheckReply(client, "431", "Content-Length: 0\r\n", NULL, 0u);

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
        CheckReply(client, types[type], "; charset=utf-8\r\n", "{}", 2u);
    }
    api->close(server);
    server = api->open(0, 0u, 50u);
    Expect(server != NULL, "timer server");
    client = Connect(server);
    Write(client, server, "G");
    (void)Await(server, LAIUE_HTTP_TIMEOUT);
    CLOSE_CLIENT(client);
    client = Connect(server);
    Write(client, server, GET "\r\n");
    (void)Await(server, LAIUE_HTTP_REQUEST);
    PlatformSleepMilliseconds(60u);
    Expect(!api->reply(server, 200u, NULL, 0u), "expired response");
    (void)Await(server, LAIUE_HTTP_TIMEOUT);
    CLOSE_CLIENT(client);
    client = Connect(server);
    Write(client, server, GET "\r\n");
    (void)Await(server, LAIUE_HTTP_REQUEST);
    api->close(server);
    CLOSE_CLIENT(client);
    LAIUE_TEST_SUCCESS();
}
