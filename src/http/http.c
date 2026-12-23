#include "http/http.h"
#include "crypto/wipe.h"
#include "platform/http_io.h"
#include "platform/system.h"

#include <string.h>

enum Phase
{
    LISTENING,
    READING,
    READY,
    WRITING
};

#define MAX_FIELDS 64u

typedef struct Client
{
    const LaiueHttpServer *server;
    PlatformHttpIo io;
    LaiueHttpRequest request;
    uint64_t accepted;
    uint32_t used;
    uint32_t dirtyBytes;
    uint32_t headers;
    uint32_t sent;
    uint32_t completion;
    enum Phase phase;
    uint32_t fields;
    uint16_t names[MAX_FIELDS];
    uint16_t values[MAX_FIELDS];
    char *data;
} Client;

struct LaiueHttpServer
{
    PlatformHttpListener listener;
    uint16_t port;
    uint32_t timeout;
    uint32_t limit;
    uint32_t flags;
    uint32_t count;
    uint32_t next;
    Client *current;
    Client *clients;
};

/* Emit at most ten decimal digits. The runtime has no formatted I/O. */
static uint32_t Decimal(char *out, uint32_t value)
{
    char reversed[10];
    uint32_t n = 0u;
    do
    {
        reversed[n++] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value != 0u);
    for (uint32_t i = 0u; i < n; ++i)
        out[i] = reversed[n - i - 1u];
    return n;
}

LaiueHttpServer *LaiueHttpOpen(uint16_t port, uint32_t maxBodyBytes, uint32_t timeoutMs)
{
    return LaiueHttpOpenPool(port, maxBodyBytes, timeoutMs, 1u, 0u);
}

LaiueHttpServer *LaiueHttpOpenPool(uint16_t port, uint32_t maxBodyBytes, uint32_t timeoutMs,
                                   uint32_t maxClients, uint32_t flags)
{
    if (!maxClients || maxClients > LAIUE_HTTP_MAX_CLIENTS ||
        maxBodyBytes > LAIUE_HTTP_MAX_BODY_BYTES / maxClients || timeoutMs == 0u ||
        timeoutMs > LAIUE_HTTP_MAX_TIMEOUT_MS || (flags & ~LAIUE_HTTP_STRICT_BROWSER))
        return NULL;
    const size_t stride = LAIUE_HTTP_HEADER_BYTES + maxBodyBytes;
    LaiueHttpServer *server =
        PlatformAllocate(sizeof(*server) + maxClients * (sizeof(Client) + stride), true);
    if (!server)
        return NULL;
    if (!PlatformHttpListen(&server->listener, &port))
    {
        PlatformFree(server);
        return NULL;
    }
    server->port = port;
    server->timeout = timeoutMs;
    server->limit = maxBodyBytes;
    server->flags = flags;
    server->count = maxClients;
    server->clients = (Client *)(server + 1);
    char *data = (char *)(server->clients + maxClients);
    for (uint32_t i = 0u; i < maxClients; ++i)
    {
        server->clients[i].server = server;
        server->clients[i].data = data + i * stride;
    }
    return server;
}

uint16_t LaiueHttpPort(const LaiueHttpServer *server)
{
    return server != NULL ? server->port : 0u;
}

static void Disconnect(Client *s)
{
    if (s->phase != LISTENING)
    {
        PlatformHttpDisconnect(&s->io);
        /* An Authorization header, request body, or response can contain
         * credentials. The response may be smaller than the request, so wipe
         * the full high-water span rather than the current message length. */
        CryptoWipe(s->data, s->dirtyBytes);
        s->dirtyBytes = 0u;
        s->phase = LISTENING;
        s->request = (LaiueHttpRequest){0};
        s->used = 0u;
        s->headers = 0u;
        s->fields = 0u;
    }
}

static void DisconnectAll(LaiueHttpServer *server)
{
    for (uint32_t i = 0u; i < server->count; ++i)
        Disconnect(&server->clients[i]);
}

void LaiueHttpClose(LaiueHttpServer *server)
{
    if (server)
    {
        DisconnectAll(server);
        PlatformHttpClose(&server->listener);
        PlatformFree(server);
    }
}

void LaiueHttpCancel(LaiueHttpServer *server)
{
    if (!server)
        return;
    if (server->current)
        Disconnect(server->current);
    else
        DisconnectAll(server);
    server->current = NULL;
}

static bool Equal(const char *begin, const char *end, const char *lower)
{
    while (begin != end && *lower)
    {
        char c = *begin++;
        if (c >= 'A' && c <= 'Z')
            c = (char)(c + ('a' - 'A'));
        if (c != *lower++)
            return false;
    }
    return begin == end && *lower == '\0';
}

static const char *Lookup(const Client *s, const char *name, const char *end)
{
    for (uint32_t i = 0u; i < s->fields; ++i)
        if (Equal(name, end, s->data + s->names[i]))
            return s->data + s->values[i];
    return NULL;
}

const char *LaiueHttpHeader(const LaiueHttpServer *server, const char *name)
{
    const Client *s = server ? server->current : NULL;
    if (!s || s->phase != READY || !name)
        return NULL;
    for (uint32_t i = 0u; i < LAIUE_HTTP_HEADER_BYTES; ++i)
        if (!name[i])
            return Lookup(s, name, name + i);
    return NULL;
}

static bool Authority(const char *begin, const char *end, uint16_t port)
{
    char local[] = "127.0.0.1:00000";
    const uint32_t n = 10u + Decimal(local + 10u, port);
    return (size_t)(end - begin) == n && memcmp(begin, local, n) == 0;
}

/* Return the error response code, or zero. Header bytes are already bounded
 * and never examined as a C string. Terminate each validated field in place. */
static uint32_t Parse(Client *s)
{
    char *p = s->data;
    const char *end = p + s->headers;
    if (end - p >= 4 && memcmp(p, "GET ", 4u) == 0)
    {
        s->request.method = LAIUE_HTTP_GET;
        p += 4;
    }
    else if (end - p >= 5 && memcmp(p, "POST ", 5u) == 0)
    {
        s->request.method = LAIUE_HTTP_POST;
        p += 5;
    }
    else
        return 400u;
    if (end - p < 2 || *p != '/' || p[1] == '/')
        return 400u;
    s->request.target = p;
    while (p < end && *p != ' ')
    {
        if (*p < '!' || *p > '~' || *p == '#' || *p == '\\')
            return 400u;
        ++p;
    }
    if (end - p < 11 || memcmp(p, " HTTP/1.1\r\n", 11u) != 0)
        return 400u;
    *p = '\0';
    p += 11;
    bool host = false, length = false;
    while (end - p > 2)
    {
        if (s->fields == MAX_FIELDS)
            return 431u;
        char *name = p;
        while (p < end && *p != ':')
        {
            if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
                  (*p >= '0' && *p <= '9') || *p == '-' || *p == '_'))
                return 400u;
            ++p;
        }
        if (p == end || p == name)
            return 400u;
        char *colon = p++;
        if (Lookup(s, name, colon))
            return 400u;
        for (char *c = name; c < colon; ++c)
            if (*c >= 'A' && *c <= 'Z')
                *c = (char)(*c + ('a' - 'A'));
        *colon = '\0';
        while (p < end && (*p == ' ' || *p == '\t'))
            ++p;
        const char *value = p;
        while (p < end && *p != '\r')
        {
            if ((*p < ' ' && *p != '\t') || *p > '~')
                return 400u;
            ++p;
        }
        if (end - p < 2 || p[1] != '\n')
            return 400u;
        char *stop = p;
        while (stop != value && (stop[-1] == ' ' || stop[-1] == '\t'))
            --stop;
        p += 2;
        *stop = '\0';
        s->names[s->fields] = (uint16_t)(name - s->data);
        s->values[s->fields++] = (uint16_t)(value - s->data);
        if (Equal(name, colon, "host"))
        {
            if (!Authority(value, stop, s->server->port))
                return 400u;
            host = true;
        }
        else if (Equal(name, colon, "content-length"))
        {
            if (value == stop)
                return 400u;
            length = true;
            while (value < stop)
            {
                if (*value < '0' || *value > '9')
                    return 400u;
                /* The previous value is at most 16 MiB. */
                s->request.size = s->request.size * 10u + (uint32_t)(*value++ - '0');
                if (s->request.size > s->server->limit)
                    return 413u;
            }
        }
        else if (Equal(name, colon, "origin"))
        {
            if (stop - value < 7 || memcmp(value, "http://", 7u) != 0 ||
                !Authority(value + 7, stop, s->server->port))
                return 403u;
        }
        else if (Equal(name, colon, "sec-fetch-site"))
        {
            if (!Equal(value, stop, "same-origin") && !Equal(value, stop, "none"))
                return 403u;
        }
        else if (Equal(name, colon, "transfer-encoding") || Equal(name, colon, "upgrade") ||
                 Equal(name, colon, "expect") || Equal(name, colon, "trailer") ||
                 Equal(name, colon, "forwarded") ||
                 (colon - name >= 6 && Equal(name, name + 6, "proxy-")) ||
                 (colon - name >= 12 && Equal(name, name + 12, "x-forwarded-")))
            return 400u;
    }
    if (end - p != 2 || !host || (s->request.method == LAIUE_HTTP_GET && s->request.size))
        return 400u;
    if (s->request.method == LAIUE_HTTP_POST && !length)
        return 411u;
    if (s->used - s->headers > s->request.size)
        return 400u;
    if (s->request.size)
        s->request.body = (const uint8_t *)end;
    return 0u;
}

static const char *const types[] = {
    "application/octet-stream",       "text/html; charset=utf-8",        "text/css; charset=utf-8",
    "text/javascript; charset=utf-8", "application/json; charset=utf-8",
};

static void QueueReply(Client *s, uint32_t status, uint32_t type, const void *body, uint32_t size,
                       uint32_t completion)
{
    static const char prefix[] = "HTTP/1.1 000 \r\nConnection: close\r\nCache-Control: no-store\r\n"
                                 "X-Content-Type-Options: nosniff\r\nContent-Type: ";
    static const char policy[] =
        "Content-Security-Policy: default-src 'self'; frame-ancestors 'none'; "
        "base-uri 'none'; form-action 'none'\r\nReferrer-Policy: no-referrer\r\n";
    char header[192 + sizeof(policy)];
    uint32_t n = (uint32_t)sizeof(prefix) - 1u;
    memcpy(header, prefix, n);
    (void)Decimal(header + 9, status);
    for (const char *c = types[type]; *c; ++c)
        header[n++] = *c;
    header[n++] = '\r';
    header[n++] = '\n';
    if (s->server->flags & LAIUE_HTTP_STRICT_BROWSER)
    {
        memcpy(header + n, policy, sizeof(policy) - 1u);
        n += (uint32_t)sizeof(policy) - 1u;
    }
    if (status != 204u && status != 304u)
    {
        static const char field[] = "Content-Length: ";
        memcpy(header + n, field, sizeof(field) - 1u);
        n += (uint32_t)sizeof(field) - 1u;
        n += Decimal(header + n, size);
        header[n++] = '\r';
        header[n++] = '\n';
    }
    header[n++] = '\r';
    header[n++] = '\n';
    if (size)
        memmove(s->data + n, body, size);
    memcpy(s->data, header, n);
    s->used = n + size;
    if (s->dirtyBytes < s->used)
        s->dirtyBytes = s->used;
    s->sent = 0u;
    s->completion = completion;
    s->phase = WRITING;
}

static bool Expired(const Client *s)
{
    return PlatformMonotonicMilliseconds() - s->accepted >= s->server->timeout;
}

bool LaiueHttpReply(LaiueHttpServer *s, uint32_t status, const void *body, uint32_t size)
{
    return LaiueHttpReplyTyped(s, status, LAIUE_HTTP_BINARY, body, size);
}

bool LaiueHttpReplyTyped(LaiueHttpServer *server, uint32_t status, uint32_t type, const void *body,
                         uint32_t size)
{
    Client *s = server ? server->current : NULL;
    if (s == NULL || s->phase != READY || status < 200u || status > 599u ||
        type >= sizeof(types) / sizeof(types[0]) || size > s->server->limit ||
        (size && (!body || status == 204u || status == 205u || status == 304u)) || Expired(s))
        return false;
    QueueReply(s, status, type, body, size, LAIUE_HTTP_SENT);
    return true;
}

static uint32_t Finish(Client *s, uint32_t result)
{
    Disconnect(s);
    return result;
}

static uint32_t Receive(Client *s)
{
    const uint32_t capacity = s->headers ? s->headers + s->request.size : LAIUE_HTTP_HEADER_BYTES;
    const uint32_t start = s->used;
    const int32_t n = PlatformHttpReceive(&s->io, s->data + start, capacity - start);
    if (n < 0)
        return Finish(s, LAIUE_HTTP_ERROR);
    if (n == 0)
        return LAIUE_HTTP_PENDING;
    s->used += (uint32_t)n;
    if (s->dirtyBytes < s->used)
        s->dirtyBytes = s->used;
    if (!s->headers)
    {
        /* Inspect each possible delimiter once, including a split CRLF. */
        for (uint32_t i = start < 3u ? 3u : start; i < s->used; ++i)
        {
            if (s->data[i] == '\n' && memcmp(s->data + i - 3u, "\r\n\r\n", 4u) == 0)
            {
                s->headers = i + 1u;
                break;
            }
        }
        const uint32_t error = s->headers ? Parse(s) : (s->used == capacity ? 431u : 0u);
        if (error)
            QueueReply(s, error, LAIUE_HTTP_BINARY, NULL, 0u, LAIUE_HTTP_REJECTED);
    }
    if (s->phase == READING && s->headers && s->used == s->headers + s->request.size)
        s->phase = READY;
    return LAIUE_HTTP_PENDING;
}

static uint32_t Advance(Client *s, LaiueHttpRequest *request)
{
    if (Expired(s))
        return Finish(s, LAIUE_HTTP_TIMEOUT);
    if (s->phase == READING && Receive(s) == LAIUE_HTTP_ERROR)
        return LAIUE_HTTP_ERROR;
    if (s->phase == READY)
    {
        *request = s->request;
        return LAIUE_HTTP_REQUEST;
    }
    if (s->phase == WRITING)
    {
        const int32_t n = PlatformHttpSend(&s->io, s->data + s->sent, s->used - s->sent);
        if (n < 0)
            return Finish(s, LAIUE_HTTP_ERROR);
        s->sent += (uint32_t)n;
        if (s->sent == s->used)
            return Finish(s, s->completion);
    }
    return LAIUE_HTTP_PENDING;
}

uint32_t LaiueHttpPoll(LaiueHttpServer *server, LaiueHttpRequest *request)
{
    if (!request)
        return LAIUE_HTTP_ERROR;
    *request = (LaiueHttpRequest){0};
    if (!server)
        return LAIUE_HTTP_ERROR;

    /* Keep borrowed bytes and completion events tied to the same request.
     * An incomplete header or body never claims this slot. */
    if (server->current)
    {
        const uint32_t event = Advance(server->current, request);
        if (server->current->phase == LISTENING)
            server->current = NULL;
        return event;
    }

    bool triedAccept = false;
    for (uint32_t i = 0; i < server->count; ++i)
    {
        Client *s = &server->clients[server->next];
        if (++server->next == server->count)
            server->next = 0u;
        if (s->phase == LISTENING)
        {
            if (triedAccept)
                continue;
            triedAccept = true;
            const int32_t accepted = PlatformHttpAccept(&server->listener, &s->io);
            if (accepted < 0)
                return LAIUE_HTTP_ERROR;
            if (!accepted)
                continue;
            s->accepted = PlatformMonotonicMilliseconds();
            s->phase = READING;
        }
        const uint32_t event = Advance(s, request);
        if (event == LAIUE_HTTP_REQUEST)
            server->current = s;
        if (event != LAIUE_HTTP_PENDING)
            return event;
    }
    return LAIUE_HTTP_PENDING;
}
