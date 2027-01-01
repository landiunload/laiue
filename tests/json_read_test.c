#include "json/json_service.h"
#include "test_runtime.h"

#include <string.h>

static void Check(bool passed, const char *message)
{
    if (!passed)
    {
        LaiueTestRuntimeWrite(message);
        LaiueTestRuntimeExit(1);
    }
}

#define CHECK(expr) Check((expr), "JSON read line " LAIUE_TEST_STRINGIFY(__LINE__) ": " #expr "\n")
#define OK(call) CHECK((call) == LAIUE_JSON_OK)
#define SPAN(text) text, sizeof(text) - 1u
#define COUNT(items) (sizeof(items) / sizeof((items)[0]))

static const char document[] = " {\"id\":[-1.20E+3,true,false,null,{},[]],"
                               "\"k\\u0000\":\"plain\",\"id\":\"\\uD83C\\uDF0D\"}\n";

static const struct
{
    uint32_t kind, depth;
    size_t offset;
    const char *data;
    size_t size;
} expected[] = {
    {LAIUE_JSON_BEGIN_OBJECT, 0, 1, SPAN("{")},
    {LAIUE_JSON_KEY, 1, 2, SPAN("id")},
    {LAIUE_JSON_BEGIN_ARRAY, 1, 7, SPAN("[")},
    {LAIUE_JSON_NUMBER, 2, 8, SPAN("-1.20E+3")},
    {LAIUE_JSON_TRUE, 2, 17, SPAN("true")},
    {LAIUE_JSON_FALSE, 2, 22, SPAN("false")},
    {LAIUE_JSON_NULL, 2, 28, SPAN("null")},
    {LAIUE_JSON_BEGIN_OBJECT, 2, 33, SPAN("{")},
    {LAIUE_JSON_END_OBJECT, 2, 34, SPAN("}")},
    {LAIUE_JSON_BEGIN_ARRAY, 2, 36, SPAN("[")},
    {LAIUE_JSON_END_ARRAY, 2, 37, SPAN("]")},
    {LAIUE_JSON_END_ARRAY, 1, 38, SPAN("]")},
    {LAIUE_JSON_KEY, 1, 40, SPAN("k\0")},
    {LAIUE_JSON_STRING, 1, 50, SPAN("plain")},
    {LAIUE_JSON_KEY, 1, 58, SPAN("id")},
    {LAIUE_JSON_STRING, 1, 63, SPAN("\xf0\x9f\x8c\x8d")},
    {LAIUE_JSON_END_OBJECT, 0, 77, SPAN("}")},
};

typedef struct
{
    size_t count, stop;
} Trace;

static bool Visit(void *context, const LaiueJsonEventV1 *event)
{
    Trace *trace = context;
    const size_t i = trace->count++;
    CHECK(i < COUNT(expected) && event && event->kind == expected[i].kind);
    CHECK(event->depth == expected[i].depth && event->offset == expected[i].offset);
    CHECK(event->size == expected[i].size && !memcmp(event->data, expected[i].data, event->size));
    if (event->kind != LAIUE_JSON_KEY && event->kind != LAIUE_JSON_STRING)
        CHECK(event->data == document + event->offset);
    else if (event->offset != 40u && event->offset != 63u)
        CHECK(event->data == document + event->offset + 1u);
    return i != trace->stop;
}

static void Events(const LaiueJsonServiceV1 *api)
{
    char scratch[4];
    size_t offset = SIZE_MAX;
    for (size_t stop = 0u; stop <= COUNT(expected); ++stop)
    {
        Trace trace = {.stop = stop};
        const uint32_t status =
            api->read(SPAN(document), scratch, sizeof(scratch), Visit, &trace, &offset);
        if (stop == COUNT(expected))
        {
            CHECK(status == LAIUE_JSON_OK && offset == sizeof(document) - 1u);
            CHECK(trace.count == stop);
        }
        else
        {
            CHECK(status == LAIUE_JSON_CANCELLED && offset == expected[stop].offset);
            CHECK(trace.count == stop + 1u);
        }
    }

    /* Do not read past a cancellation to report a later syntax error. */
    Trace first = {0};
    CHECK(LaiueJsonRead(document, 3u, NULL, 0u, Visit, &first, &offset) == LAIUE_JSON_CANCELLED);
    CHECK(first.count == 1u && offset == 1u);
    for (size_t n = 0u; n < sizeof(document) - 2u; ++n)
        CHECK(LaiueJsonRead(document, n, NULL, 0u, NULL, NULL, NULL) == LAIUE_JSON_MALFORMED);
    OK(LaiueJsonRead(SPAN(document), NULL, 0u, NULL, NULL, &offset));
    CHECK(offset == sizeof(document) - 1u);
}

static const char encoded[] =
    " \t\"abcdefgh\\\"\\\\\\/\\b\\f\\n\\r\\t\\u0000\\u007F\\u0080\\u07ff\\u0800"
    "\\ud7ff\\uE000\\uFFFF\\ud800\\udc00\\uDbFf\\udFfF\xe2\x82\xac\"\r\n";
static const char decoded[] = "abcdefgh\"\\/\b\f\n\r\t\0\x7f\xc2\x80\xdf\xbf\xe0\xa0\x80"
                              "\xed\x9f\xbf\xee\x80\x80\xef\xbf\xbf\xf0\x90\x80\x80"
                              "\xf4\x8f\xbf\xbf\xe2\x82\xac";

static bool String(void *context, const LaiueJsonEventV1 *event)
{
    ++*(unsigned *)context;
    CHECK(event->kind == LAIUE_JSON_STRING && event->depth == 0u && event->offset == 2u);
    CHECK(event->size == sizeof(decoded) - 1u && !memcmp(event->data, decoded, event->size));
    return true;
}

static void Scratch(void)
{
    char storage[sizeof(decoded) + 1u];
    OK(LaiueJsonRead(SPAN(encoded), NULL, 0u, NULL, NULL, NULL));
    for (size_t capacity = 0u; capacity <= sizeof(decoded) - 1u; ++capacity)
    {
        size_t offset = SIZE_MAX;
        unsigned calls = 0u;
        memset(storage, '!', sizeof(storage));
        const uint32_t status =
            LaiueJsonRead(SPAN(encoded), storage + 1, capacity, String, &calls, &offset);
        if (capacity == sizeof(decoded) - 1u)
            CHECK(status == LAIUE_JSON_OK && calls == 1u && offset == sizeof(encoded) - 1u);
        else
            CHECK(status == LAIUE_JSON_LIMIT && calls == 0u && offset == 2u);
        CHECK(storage[0] == '!');
        for (size_t i = capacity + 1u; i < sizeof(storage); ++i)
            CHECK(storage[i] == '!');
    }
    Trace partial = {.stop = SIZE_MAX};
    size_t offset = SIZE_MAX;
    CHECK(LaiueJsonRead(SPAN(document), NULL, 0u, Visit, &partial, &offset) == LAIUE_JSON_LIMIT);
    CHECK(partial.count == 12u && offset == 40u);
}

/* A single byte in any lane of a long ASCII run must still be checked.
 * A backslash here is followed by 'a', an invalid escape. */
static void StringBytes(void)
{
    char input[50];
    memset(input, 'a', sizeof(input));
    input[0] = input[sizeof(input) - 1u] = '"';
    OK(LaiueJsonRead(input, sizeof(input), NULL, 0u, NULL, NULL, NULL));
    for (size_t i = 1u; i <= 32u; ++i)
    {
        for (unsigned c = 0u; c < 256u; ++c)
        {
            input[i] = (char)c;
            const bool valid = c >= 32u && c < 128u && c != '"' && c != '\\';
            CHECK(LaiueJsonRead(input, sizeof(input), NULL, 0u, NULL, NULL, NULL) ==
                  (valid ? LAIUE_JSON_OK : LAIUE_JSON_MALFORMED));
        }
        input[i] = 'a';
    }
}

static void Syntax(void)
{
    static const struct
    {
        const char *text;
        size_t size, offset;
    } errors[] = {
        {NULL, 0, 0},
        {SPAN(" \r\n\t"), 4},
        {SPAN("\xef\xbb\xbf{}"), 0},
        {SPAN("\vtrue"), 0},
        {SPAN("{"), 1},
        {SPAN("[0, "), 4},
        {SPAN("{} 0"), 3},
        {SPAN("[}"), 1},
        {SPAN("[,]"), 1},
        {SPAN("[1,]"), 3},
        {SPAN("[1 2]"), 3},
        {SPAN("{1:0}"), 1},
        {SPAN("{\"a\" 0}"), 5},
        {SPAN("{\"\":}"), 4},
        {SPAN("{\"a\":0,}"), 7},
        {SPAN("{\"a\":0]"), 6},
        {SPAN("  tru"), 2},
        {SPAN(" [1e+]"), 2},
        {SPAN(" \"abc"), 1},
        {SPAN("\"a\0b\""), 0},
        {SPAN(" [\"\\x00\"]"), 2},
        {SPAN("\"\\u000g\""), 0},
        {SPAN("\"\\u000\""), 0},
        {SPAN("\"\\uD800\""), 0},
        {SPAN("\"\\uDC00\""), 0},
        {SPAN("\"\\uD800\\u0000\""), 0},
        {SPAN("\"\\uD800\\uDBFF\""), 0},
        {SPAN("{\"\\uDFFF\":0}"), 1},
        {SPAN("\"\xc0\x80\""), 0},
        {SPAN("\"\xed\xa0\x80\""), 0},
        {SPAN("\"\xe2\x82\""), 0},
        {SPAN("\"abcdefgh\xf4\x90\x80\x80\""), 0},
        {SPAN("\"\\n\xff\""), 0},
    };
    for (size_t i = 0u; i < COUNT(errors); ++i)
    {
        size_t offset = SIZE_MAX;
        CHECK(LaiueJsonRead(errors[i].text, errors[i].size, NULL, 0u, NULL, NULL, &offset) ==
              LAIUE_JSON_MALFORMED);
        CHECK(offset == errors[i].offset);
    }
    static const struct
    {
        const char *text;
        size_t size;
    } invalid[] = {{SPAN("+1")},       {SPAN("-")},      {SPAN("01")},
                   {SPAN("-01")},      {SPAN(".5")},     {SPAN("1.")},
                   {SPAN("1e")},       {SPAN("1e--1")},  {SPAN("NaN")},
                   {SPAN("Infinity")}, {SPAN("0x1")},    {SPAN("truefalse")},
                   {SPAN("null0")},    {SPAN("True")},   {SPAN("NULL")},
                   {SPAN("false,")},   {SPAN("[0,,1]")}, {SPAN("{\"a\":0 \"b\":1}")}};
    for (size_t i = 0u; i < COUNT(invalid); ++i)
        CHECK(LaiueJsonRead(invalid[i].text, invalid[i].size, NULL, 0u, NULL, NULL, NULL) ==
              LAIUE_JSON_MALFORMED);
    OK(LaiueJsonRead(SPAN("[\"\",true, null, false, -0, 1E9999,18446744073709551616]"), NULL, 0u,
                     NULL, NULL, NULL));
    OK(LaiueJsonRead(SPAN(" \r\n-0.00e+9\t"), NULL, 0u, NULL, NULL, NULL));
}

static void Depth(void)
{
    LaiueJsonWriterV1 writer = {.structSize = sizeof(writer)};
    char data[160];
    size_t size = 0u, offset = SIZE_MAX;
    OK(LaiueJsonInit(&writer, data, sizeof(data)));
    OK(LaiueJsonBeginObject(&writer));
    OK(LaiueJsonKey(&writer, SPAN("a")));
    for (unsigned i = 1u; i < LAIUE_JSON_MAX_DEPTH; ++i)
        OK(LaiueJsonBeginArray(&writer));
    OK(LaiueJsonU64(&writer, UINT64_MAX));
    for (unsigned i = 0u; i < LAIUE_JSON_MAX_DEPTH; ++i)
        OK(LaiueJsonEnd(&writer));
    OK(LaiueJsonFinish(&writer, &size));
    OK(LaiueJsonRead(data, size, NULL, 0u, NULL, NULL, &offset));
    CHECK(offset == size);
    data[size - 1u] = ']';
    CHECK(LaiueJsonRead(data, size, NULL, 0u, NULL, NULL, &offset) == LAIUE_JSON_MALFORMED);
    CHECK(offset == size - 1u);
    data[5u + LAIUE_JSON_MAX_DEPTH - 1u] = '{';
    CHECK(LaiueJsonRead(data, size, NULL, 0u, NULL, NULL, &offset) == LAIUE_JSON_LIMIT);
    CHECK(offset == 5u + LAIUE_JSON_MAX_DEPTH - 1u);
}

typedef struct
{
    uint8_t kind, depth;
    char byte;
} DepthToken;

typedef struct
{
    DepthToken tokens[5u * LAIUE_JSON_MAX_DEPTH + 1u];
    size_t count, next;
} DepthTrace;

static bool VisitDepth(void *context, const LaiueJsonEventV1 *event)
{
    DepthTrace *trace = context;
    CHECK(trace->next < trace->count && event && event->data);
    const DepthToken token = trace->tokens[trace->next++];
    CHECK(event->kind == token.kind && event->depth == token.depth);
    CHECK(event->size == 1u && event->data[0] == token.byte);
    return true;
}

/* The high bit selects the root. Write a sibling after each child closes
 * so a lost parent kind also changes the next key or value. */
static void Nested(uint64_t objects)
{
    DepthTrace trace = {0};
    LaiueJsonWriterV1 writer = {.structSize = sizeof(writer)};
    char data[12u * LAIUE_JSON_MAX_DEPTH + 1u];
    OK(LaiueJsonInit(&writer, data, sizeof(data)));
    for (uint8_t d = 0u; d < LAIUE_JSON_MAX_DEPTH; ++d)
    {
        if (((objects >> (LAIUE_JSON_MAX_DEPTH - 1u - d)) & 1u) != 0u)
        {
            OK(LaiueJsonBeginObject(&writer));
            trace.tokens[trace.count++] = (DepthToken){LAIUE_JSON_BEGIN_OBJECT, d, '{'};
            OK(LaiueJsonKey(&writer, SPAN("a")));
            trace.tokens[trace.count++] = (DepthToken){LAIUE_JSON_KEY, (uint8_t)(d + 1u), 'a'};
        }
        else
        {
            OK(LaiueJsonBeginArray(&writer));
            trace.tokens[trace.count++] = (DepthToken){LAIUE_JSON_BEGIN_ARRAY, d, '['};
        }
    }
    OK(LaiueJsonU64(&writer, 0u));
    trace.tokens[trace.count++] = (DepthToken){LAIUE_JSON_NUMBER, LAIUE_JSON_MAX_DEPTH, '0'};
    for (uint8_t d = LAIUE_JSON_MAX_DEPTH; d; --d)
    {
        const bool object = ((objects >> (LAIUE_JSON_MAX_DEPTH - d)) & 1u) != 0u;
        if (object)
        {
            OK(LaiueJsonKey(&writer, SPAN("b")));
            trace.tokens[trace.count++] = (DepthToken){LAIUE_JSON_KEY, d, 'b'};
        }
        OK(LaiueJsonU64(&writer, 1u));
        trace.tokens[trace.count++] = (DepthToken){LAIUE_JSON_NUMBER, d, '1'};
        OK(LaiueJsonEnd(&writer));
        const uint8_t parent = (uint8_t)(d - 1u);
        trace.tokens[trace.count++] = object ? (DepthToken){LAIUE_JSON_END_OBJECT, parent, '}'}
                                             : (DepthToken){LAIUE_JSON_END_ARRAY, parent, ']'};
    }
    size_t size = 0u, offset = SIZE_MAX;
    OK(LaiueJsonFinish(&writer, &size));
    OK(LaiueJsonRead(data, size, NULL, 0u, VisitDepth, &trace, &offset));
    CHECK(offset == size && trace.next == trace.count);
}

static void Ranges(void)
{
    size_t offset = SIZE_MAX;
    char data[] = "\"abc\"";
    CHECK(LaiueJsonRead(NULL, 1u, NULL, 0u, NULL, NULL, &offset) == LAIUE_JSON_INVALID);
    CHECK(LaiueJsonRead(data, SIZE_MAX, NULL, 0u, NULL, NULL, &offset) == LAIUE_JSON_INVALID);
    CHECK(LaiueJsonRead(SPAN(data), NULL, 1u, NULL, NULL, &offset) == LAIUE_JSON_INVALID);
    CHECK(LaiueJsonRead(SPAN(data), data + 4, 1u, NULL, NULL, &offset) == LAIUE_JSON_INVALID);
    CHECK(LaiueJsonRead((const char *)&offset, 1u, NULL, 0u, NULL, NULL, &offset) ==
          LAIUE_JSON_INVALID);
    CHECK(LaiueJsonRead(SPAN(data), (char *)&offset, 1u, NULL, NULL, &offset) ==
          LAIUE_JSON_INVALID);
    CHECK(offset == SIZE_MAX);
    OK(LaiueJsonRead(SPAN(data), data + 5, 1u, NULL, NULL, &offset));
    CHECK(offset == 5u);
}

LAIUE_TEST_ENTRY(JsonReadTestEntryPoint)
{
    const LaiueJsonServiceV1 *api = LaiueJsonGetStaticServiceV1();
    const uint32_t size = LAIUE_JSON_SERVICE_V1_READER_SIZE;
    CHECK(LAIUE_JSON_SERVICE_V1_WRITER_SIZE == offsetof(LaiueJsonServiceV1, read));
    CHECK(!LaiueJsonServiceV1HasReader(NULL, size));
    CHECK(LaiueJsonServiceV1HasReader(api, size));
    CHECK(!LaiueJsonServiceV1HasReader(api, size - 1u));
    LaiueJsonServiceV1 copy = *api;
    copy.structSize = LAIUE_JSON_SERVICE_V1_WRITER_SIZE;
    CHECK(!LaiueJsonServiceV1HasReader(&copy, size));
    copy.structSize = size;
    ++copy.abiVersion;
    CHECK(!LaiueJsonServiceV1HasReader(&copy, size));
    copy = *api;
    copy.read = NULL;
    CHECK(!LaiueJsonServiceV1HasReader(&copy, size));
    Events(api);
    Scratch();
    StringBytes();
    Syntax();
    Depth();
    Nested(0u);
    Nested(UINT64_MAX);
    for (unsigned bit = 0u; bit < LAIUE_JSON_MAX_DEPTH; ++bit)
    {
        const uint64_t mask = UINT64_C(1) << bit;
        Nested(mask);
        Nested(~mask);
    }
    Nested(UINT64_C(0xaaaaaaaaaaaaaaaa));
    Nested(UINT64_C(0x5555555555555555));
    Ranges();
    LAIUE_TEST_SUCCESS();
}
