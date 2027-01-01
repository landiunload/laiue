#include "json/json_service.h"
#include "test_runtime.h"

#include <string.h>

typedef LaiueJsonWriterV1 Writer;
typedef struct
{
    const char *text;
    size_t size;
} TestSpan;

static void Check(bool passed, const char *message)
{
    if (!passed)
    {
        LaiueTestRuntimeWrite(message);
        LaiueTestRuntimeExit(1);
    }
}

#define CHECK(expr) Check((expr), "JSON line " LAIUE_TEST_STRINGIFY(__LINE__) ": " #expr "\n")
#define OK(call) CHECK((call) == LAIUE_JSON_OK)
#define SPAN(text) text, sizeof(text) - 1u

static void Latched(Writer *w, uint32_t status)
{
    size_t written = SIZE_MAX;
    CHECK(w->status == status);
    CHECK(LaiueJsonNullValue(w) == status);
    CHECK(LaiueJsonFinish(w, &written) == status && written == SIZE_MAX);
}

static bool Document(const LaiueJsonServiceV1 *api, Writer *w)
{
    return api->beginObject(w) == LAIUE_JSON_OK && api->key(w, SPAN("k\"\0")) == LAIUE_JSON_OK &&
           api->beginArray(w) == LAIUE_JSON_OK && api->i64(w, INT64_MIN) == LAIUE_JSON_OK &&
           api->i64(w, INT64_MAX) == LAIUE_JSON_OK && api->u64(w, UINT64_MAX) == LAIUE_JSON_OK &&
           api->u64(w, 0u) == LAIUE_JSON_OK &&
           api->number(w, SPAN("-0.007E+21")) == LAIUE_JSON_OK &&
           api->boolean(w, true) == LAIUE_JSON_OK && api->boolean(w, false) == LAIUE_JSON_OK &&
           api->nullValue(w) == LAIUE_JSON_OK && api->string(w, NULL, 0u) == LAIUE_JSON_OK &&
           api->beginObject(w) == LAIUE_JSON_OK && api->end(w) == LAIUE_JSON_OK &&
           api->beginArray(w) == LAIUE_JSON_OK && api->end(w) == LAIUE_JSON_OK &&
           api->end(w) == LAIUE_JSON_OK && api->key(w, NULL, 0u) == LAIUE_JSON_OK &&
           api->string(w, SPAN("a\x01\n\xe2\x82\xac")) == LAIUE_JSON_OK &&
           api->end(w) == LAIUE_JSON_OK;
}

static void Capacity(const LaiueJsonServiceV1 *api)
{
    const char expected[] = "{\"k\\\"\\u0000\":[-9223372036854775808,9223372036854775807,"
                            "18446744073709551615,0,-0.007E+21,true,false,null,\"\",{},[]],"
                            "\"\":\"a\\u0001\\n\xe2\x82\xac\"}";
    Writer w = {.structSize = sizeof(w)};
    size_t need = 0u;
    OK(api->init(&w, NULL, 0u));
    CHECK(Document(api, &w));
    OK(api->finish(&w, &need));
    CHECK(need == sizeof(expected) - 1u);

    /* Fail at every byte boundary, then reuse the same writer. */
    char storage[sizeof(expected) + 2u];
    for (size_t capacity = 0u; capacity <= need + 1u; ++capacity)
    {
        memset(storage, '!', sizeof(storage));
        OK(api->init(&w, storage + 1, capacity));
        CHECK(Document(api, &w) == (capacity >= need));
        if (capacity < need)
            Latched(&w, LAIUE_JSON_LIMIT);
        else
        {
            size_t written = 0u;
            OK(api->finish(&w, &written));
            CHECK(written == need && !memcmp(storage + 1, expected, need));
            CHECK(api->beginArray(&w) == LAIUE_JSON_STATE);
            written = 0u;
            OK(api->finish(&w, &written));
            CHECK(written == need && !memcmp(storage + 1, expected, need));
        }
        CHECK(storage[0] == '!');
        for (size_t i = 1u + (capacity < need ? capacity : need); i < sizeof(storage); ++i)
            CHECK(storage[i] == '!');
    }
}

static void Strings(void)
{
    /* UTF-8 boundaries on both sides of the surrogate range, up to U+10FFFF. */
#define JSON_UNICODE_EDGES                                                                         \
    "\x7f\xc2\x80\xdf\xbf\xe0\xa0\x80\xed\x9f\xbf\xee\x80\x80\xef\xbf\xbf\xf0\x90\x80\x80\xf4\x8f" \
    "\xbf\xbf"
    const char input[] = "\x00\x01\x02\x03\x04\x05\x06\x07\b\t\n\x0b\f\r\x0e\x0f"
                         "\x10\x11\x12\x13\x14\x15\x16\x17\x18\x19\x1a\x1b\x1c\x1d\x1e\x1f"
                         "\"\\/" JSON_UNICODE_EDGES;
    const char expected[] = "\"\\u0000\\u0001\\u0002\\u0003\\u0004\\u0005\\u0006\\u0007"
                            "\\b\\t\\n\\u000b\\f\\r\\u000e\\u000f"
                            "\\u0010\\u0011\\u0012\\u0013\\u0014\\u0015\\u0016\\u0017"
                            "\\u0018\\u0019\\u001a\\u001b\\u001c\\u001d\\u001e\\u001f"
                            "\\\"\\\\/" JSON_UNICODE_EDGES "\"";
#undef JSON_UNICODE_EDGES
    char output[sizeof(expected) - 1u];
    Writer w = {.structSize = sizeof(w)};
    size_t written = 0u;
    OK(LaiueJsonInit(&w, output, sizeof(output)));
    OK(LaiueJsonString(&w, SPAN(input)));
    OK(LaiueJsonFinish(&w, &written));
    CHECK(written == sizeof(output) && !memcmp(output, expected, written));

    static const TestSpan invalid[] = {{SPAN("\x80")},
                                       {SPAN("\xbf")},
                                       {SPAN("\xc0\x80")},
                                       {SPAN("\xc1\xbf")},
                                       {SPAN("\xc2")},
                                       {SPAN("\xdf!")},
                                       {SPAN("\xe0\x9f\xbf")},
                                       {SPAN("\xe1\x80")},
                                       {SPAN("\xed\xa0\x80")},
                                       {SPAN("\xed\xbf\xbf")},
                                       {SPAN("\xef\x80!")},
                                       {SPAN("\xf0\x8f\xbf\xbf")},
                                       {SPAN("\xf0\x90\x80")},
                                       {SPAN("\xf4\x90\x80\x80")},
                                       {SPAN("\xf5\x80\x80\x80")},
                                       {SPAN("abcdefgh\xff")}};
    for (size_t i = 0u; i < sizeof(invalid) / sizeof(*invalid); ++i)
    {
        const char *s = invalid[i].text;
        const size_t size = invalid[i].size;
        OK(LaiueJsonInit(&w, output, sizeof(output)));
        CHECK(LaiueJsonString(&w, s, size) == LAIUE_JSON_MALFORMED);
        Latched(&w, LAIUE_JSON_MALFORMED);
        OK(LaiueJsonInit(&w, NULL, 0u));
        OK(LaiueJsonBeginObject(&w));
        CHECK(LaiueJsonKey(&w, s, size) == LAIUE_JSON_MALFORMED);
        Latched(&w, LAIUE_JSON_MALFORMED);
    }
}

static void Numbers(void)
{
    Writer w = {.structSize = sizeof(w)};
    static const TestSpan invalid[] = {
        {NULL, 0u},     {SPAN("+1")},    {SPAN("-")},    {SPAN("00")},       {SPAN("-01")},
        {SPAN(".1")},   {SPAN("0.")},    {SPAN("1.e4")}, {SPAN("1e")},       {SPAN("1e+")},
        {SPAN("-0E-")}, {SPAN("1.2.3")}, {SPAN(" 0")},   {SPAN("0\n")},      {SPAN("1\0")},
        {SPAN("1,2")},  {SPAN("0xff")},  {SPAN("NaN")},  {SPAN("Infinity")}, {SPAN("0],\"x\":1")}};
    for (size_t i = 0u; i < sizeof(invalid) / sizeof(*invalid); ++i)
    {
        OK(LaiueJsonInit(&w, NULL, 0u));
        CHECK(LaiueJsonNumber(&w, invalid[i].text, invalid[i].size) == LAIUE_JSON_MALFORMED);
        Latched(&w, LAIUE_JSON_MALFORMED);
    }
    const char bytes[] = {'-', '0', 'e', '-', '8'};
    const char expected[] = "[-0e-8,0,123456789012345678901234.567890,1E9999]";
    char output[sizeof(expected) - 1u];
    size_t written = 0u;
    OK(LaiueJsonInit(&w, output, sizeof(output)));
    OK(LaiueJsonBeginArray(&w));
    OK(LaiueJsonNumber(&w, bytes, sizeof(bytes)));
    OK(LaiueJsonNumber(&w, SPAN("0")));
    OK(LaiueJsonNumber(&w, SPAN("123456789012345678901234.567890")));
    OK(LaiueJsonNumber(&w, SPAN("1E9999")));
    OK(LaiueJsonEnd(&w));
    OK(LaiueJsonFinish(&w, &written));
    CHECK(written == sizeof(output) && !memcmp(output, expected, written));
}

static void Depth(void)
{
    CHECK(LAIUE_JSON_MAX_DEPTH == 64u);
    Writer w = {.structSize = sizeof(w)};
    char data[256];
    size_t written = 0u;
    /* The outer object kind must survive 63 nested arrays. */
    OK(LaiueJsonInit(&w, data, sizeof(data)));
    OK(LaiueJsonBeginObject(&w));
    OK(LaiueJsonKey(&w, SPAN("a")));
    for (unsigned i = 1u; i < LAIUE_JSON_MAX_DEPTH; ++i)
        OK(LaiueJsonBeginArray(&w));
    OK(LaiueJsonI64(&w, -1));
    for (unsigned i = 1u; i < LAIUE_JSON_MAX_DEPTH; ++i)
        OK(LaiueJsonEnd(&w));
    OK(LaiueJsonKey(&w, SPAN("b")));
    OK(LaiueJsonBeginObject(&w));
    OK(LaiueJsonEnd(&w));
    OK(LaiueJsonEnd(&w));
    OK(LaiueJsonFinish(&w, &written));
    CHECK(written == 5u + 63u + 2u + 63u + 8u);
    CHECK(!memcmp(data, "{\"a\":", 5u) && !memcmp(data + 68, "-1", 2u));
    CHECK(!memcmp(data + 133, ",\"b\":{}}", 8u));
    for (unsigned i = 0u; i < 63u; ++i)
        CHECK(data[5u + i] == '[' && data[70u + i] == ']');

    OK(LaiueJsonInit(&w, NULL, 0u));
    for (unsigned i = 0u; i < LAIUE_JSON_MAX_DEPTH; ++i)
        OK(LaiueJsonBeginArray(&w));
    CHECK(LaiueJsonBeginObject(&w) == LAIUE_JSON_LIMIT);
    Latched(&w, LAIUE_JSON_LIMIT);
}

static void InvalidCalls(void)
{
    Writer w = {.structSize = sizeof(w)};
    size_t size = SIZE_MAX;
    CHECK(LaiueJsonInit(NULL, NULL, 0u) == LAIUE_JSON_INVALID);
    CHECK(LaiueJsonString(&w, NULL, 0u) == LAIUE_JSON_STATE);
    --w.structSize;
    CHECK(LaiueJsonInit(&w, NULL, 0u) == LAIUE_JSON_INVALID);
    w.structSize = sizeof(w);
    CHECK(LaiueJsonInit(&w, NULL, 1u) == LAIUE_JSON_INVALID);
    OK(LaiueJsonInit(&w, NULL, 0u));
    CHECK(LaiueJsonString(&w, NULL, 1u) == LAIUE_JSON_INVALID);
    Latched(&w, LAIUE_JSON_INVALID);
    OK(LaiueJsonInit(&w, NULL, 0u));
    OK(LaiueJsonBeginObject(&w));
    CHECK(LaiueJsonKey(&w, NULL, 1u) == LAIUE_JSON_INVALID);
    OK(LaiueJsonInit(&w, NULL, 0u));
    CHECK(LaiueJsonNumber(&w, NULL, 1u) == LAIUE_JSON_INVALID);
    OK(LaiueJsonInit(&w, NULL, 0u));
    OK(LaiueJsonNullValue(&w));
    CHECK(LaiueJsonFinish(&w, NULL) == LAIUE_JSON_INVALID);

    OK(LaiueJsonInit(&w, NULL, 0u));
    CHECK(LaiueJsonFinish(&w, &size) == LAIUE_JSON_STATE && size == SIZE_MAX);
    Latched(&w, LAIUE_JSON_STATE);
    OK(LaiueJsonInit(&w, NULL, 0u));
    CHECK(LaiueJsonEnd(&w) == LAIUE_JSON_STATE);
    OK(LaiueJsonInit(&w, NULL, 0u));
    OK(LaiueJsonBoolean(&w, true));
    CHECK(LaiueJsonBeginObject(&w) == LAIUE_JSON_STATE);
    Latched(&w, LAIUE_JSON_STATE);
    OK(LaiueJsonInit(&w, NULL, 0u));
    OK(LaiueJsonBeginArray(&w));
    CHECK(LaiueJsonKey(&w, SPAN("k")) == LAIUE_JSON_STATE);
    OK(LaiueJsonInit(&w, NULL, 0u));
    OK(LaiueJsonBeginObject(&w));
    CHECK(LaiueJsonNullValue(&w) == LAIUE_JSON_STATE);
    OK(LaiueJsonInit(&w, NULL, 0u));
    OK(LaiueJsonBeginObject(&w));
    OK(LaiueJsonKey(&w, SPAN("k")));
    CHECK(LaiueJsonKey(&w, SPAN("k")) == LAIUE_JSON_STATE);
    OK(LaiueJsonInit(&w, NULL, 0u));
    OK(LaiueJsonBeginObject(&w));
    OK(LaiueJsonKey(&w, SPAN("k")));
    CHECK(LaiueJsonEnd(&w) == LAIUE_JSON_STATE);
    OK(LaiueJsonInit(&w, NULL, 0u));
    OK(LaiueJsonBeginArray(&w));
    OK(LaiueJsonBoolean(&w, false));
    CHECK(LaiueJsonFinish(&w, &size) == LAIUE_JSON_STATE && size == SIZE_MAX);
    Latched(&w, LAIUE_JSON_STATE);
}

static void BufferRanges(void)
{
    Writer w = {.structSize = sizeof(w)};
    size_t storage[4] = {0};
    char *bytes = (char *)storage;
    const size_t capacity = sizeof(storage);
    CHECK(LaiueJsonInit(&w, (char *)&w, sizeof(w)) == LAIUE_JSON_INVALID);
    CHECK(LaiueJsonInit(&w, bytes, SIZE_MAX) == LAIUE_JSON_INVALID);
    OK(LaiueJsonInit(&w, bytes, capacity));
    CHECK(LaiueJsonString(&w, bytes + capacity - 1u, 1u) == LAIUE_JSON_INVALID);
    Latched(&w, LAIUE_JSON_INVALID);
    OK(LaiueJsonInit(&w, bytes + 2, capacity - 2u));
    OK(LaiueJsonBeginObject(&w));
    CHECK(LaiueJsonKey(&w, bytes, 3u) == LAIUE_JSON_INVALID);
    OK(LaiueJsonInit(&w, bytes, capacity));
    CHECK(LaiueJsonNumber(&w, bytes, 1u) == LAIUE_JSON_INVALID);
    OK(LaiueJsonInit(&w, NULL, 0u));
    CHECK(LaiueJsonString(&w, (const char *)&w, 1u) == LAIUE_JSON_INVALID);
    OK(LaiueJsonInit(&w, NULL, 0u));
    CHECK(LaiueJsonNumber(&w, bytes, SIZE_MAX) == LAIUE_JSON_INVALID);
    OK(LaiueJsonInit(&w, NULL, 0u));
    CHECK(LaiueJsonString(&w, bytes, SIZE_MAX) == LAIUE_JSON_INVALID);

    OK(LaiueJsonInit(&w, bytes, capacity));
    OK(LaiueJsonNullValue(&w));
    CHECK(LaiueJsonFinish(&w, &storage[3]) == LAIUE_JSON_INVALID);
    Latched(&w, LAIUE_JSON_INVALID);
    OK(LaiueJsonInit(&w, NULL, 0u));
    OK(LaiueJsonNullValue(&w));
    CHECK(LaiueJsonFinish(&w, &w.used) == LAIUE_JSON_INVALID);

    /* Touching spans are disjoint. A rejected Finish on an already complete
     * document must not overwrite it or invalidate a later size query. */
    bytes[sizeof(size_t) - 1u] = 'x';
    OK(LaiueJsonInit(&w, bytes + sizeof(size_t), sizeof(size_t)));
    OK(LaiueJsonString(&w, bytes + sizeof(size_t) - 1u, 1u));
    OK(LaiueJsonFinish(&w, &storage[2]));
    CHECK(storage[2] == 3u);
    CHECK(LaiueJsonFinish(&w, &storage[1]) == LAIUE_JSON_INVALID);
    OK(LaiueJsonFinish(&w, &storage[0]));
    CHECK(storage[0] == 3u && !memcmp(bytes + sizeof(size_t), "\"x\"", 3u));
}

/* Keep the exceptional byte at every offset, including word boundaries
 * and a short tail. Check both isolated UTF-8 bytes and escape expansion. */
static void SpecialBytes(void)
{
    char input[40], output[48];
    Writer w = {.structSize = sizeof(w)};
    for (size_t i = 0u; i < sizeof(input); ++i)
    {
        memset(input, 'x', sizeof(input));
        for (unsigned c = 0u; c < 256u; ++c)
        {
            input[i] = (char)c;
            OK(LaiueJsonInit(&w, output, sizeof(output)));
            uint32_t status = LaiueJsonString(&w, input, sizeof(input));
            if (c >= 128u)
            {
                CHECK(status == LAIUE_JSON_MALFORMED);
                continue;
            }
            size_t length = 0;
            OK(status);
            OK(LaiueJsonFinish(&w, &length));
            const bool special = c < 32u || c == '"' || c == '\\';
            const bool shortForm = c == '\b' || c == '\t' || c == '\n' || c == '\f' || c == '\r' ||
                                   c == '"' || c == '\\';
            CHECK(length == sizeof(input) + 2u + (shortForm ? 1u : special ? 5u : 0u));
            CHECK(output[i + 1u] == (special ? '\\' : input[i]));
            CHECK(!memcmp(input, output + 1, i));
            const size_t tail = sizeof(input) - i - 1u;
            CHECK(!memcmp(input + i + 1u, output + length - tail - 1u, tail));
        }
    }
}

static bool SameString(void *context, const LaiueJsonEventV1 *event)
{
    TestSpan *expected = context;
    CHECK(expected->text && event->kind == LAIUE_JSON_STRING && event->size == expected->size);
    CHECK(!memcmp(event->data, expected->text, expected->size));
    expected->text = NULL;
    return true;
}

static void MixedUtf8(void)
{
#define MIXED_TEXT                                                                                 \
    "0123456789abcdef\xc3\xa9 \xe6\x9d\xb1 \xf0\x9f\x8c\x8d"                                       \
    "0123456789abcdef01234567"
    const char input[] = MIXED_TEXT "\"\\\0\n\xd0\x96!";
    const char escaped[] = MIXED_TEXT "\\\"\\\\\\u0000\\n\xd0\x96!\"";
    char raw[] = "\"" MIXED_TEXT "\"";
#undef MIXED_TEXT
    Writer w = {.structSize = sizeof(w)};
    char output[sizeof(escaped)], scratch[sizeof(input) - 1u];
    /* Shift all three scalars across every lane of an eight-byte scan. */
    for (size_t skip = 0u; skip < 8u; ++skip)
    {
        TestSpan value = {input + skip, sizeof(input) - 1u - skip};
        size_t written = 0u;
        OK(LaiueJsonInit(&w, output, sizeof(output)));
        OK(LaiueJsonString(&w, value.text, value.size));
        OK(LaiueJsonFinish(&w, &written));
        CHECK(written == sizeof(escaped) - skip && output[0] == '"' &&
              !memcmp(output + 1, escaped + skip, written - 1u));
        CHECK(LaiueJsonRead(output, written, scratch, value.size - 1u, SameString, &value, NULL) ==
              LAIUE_JSON_LIMIT);
        CHECK(value.text == input + skip);
        OK(LaiueJsonRead(output, written, scratch, value.size, SameString, &value, NULL));
        CHECK(!value.text);
    }

    /* Corrupt each continuation in place, then cut just before it. Keep
     * the closing quote so only the truncated scalar makes the read fail. */
    for (size_t i = 1u; i < sizeof(raw) - 2u; ++i)
    {
        const char saved = raw[i];
        if (((uint8_t)saved & 0xc0u) != 0x80u)
            continue;
        raw[i] = 'x';
        OK(LaiueJsonInit(&w, NULL, 0u));
        CHECK(LaiueJsonString(&w, raw + 1, sizeof(raw) - 3u) == LAIUE_JSON_MALFORMED);
        CHECK(LaiueJsonRead(SPAN(raw), NULL, 0u, NULL, NULL, NULL) == LAIUE_JSON_MALFORMED);
        raw[i] = '"';
        OK(LaiueJsonInit(&w, NULL, 0u));
        CHECK(LaiueJsonString(&w, raw + 1, i - 1u) == LAIUE_JSON_MALFORMED);
        CHECK(LaiueJsonRead(raw, i + 1u, NULL, 0u, NULL, NULL, NULL) == LAIUE_JSON_MALFORMED);
        raw[i] = saved;
    }
}

static void IndependentWriters(void)
{
    Writer a = {.structSize = sizeof(a)}, b = {.structSize = sizeof(b)};
    char data[7], other[4];
    size_t size = 0u;
    OK(LaiueJsonInit(&a, data, sizeof(data)));
    OK(LaiueJsonInit(&b, other, sizeof(other)));
    OK(LaiueJsonBeginObject(&a));
    OK(LaiueJsonBeginArray(&b));
    OK(LaiueJsonKey(&a, SPAN("a")));
    CHECK(LaiueJsonNullValue(&b) == LAIUE_JSON_LIMIT);
    OK(LaiueJsonI64(&a, 0));
    Latched(&b, LAIUE_JSON_LIMIT);
    OK(LaiueJsonInit(&b, other, sizeof(other)));
    OK(LaiueJsonNullValue(&b));
    OK(LaiueJsonEnd(&a));
    OK(LaiueJsonFinish(&b, &size));
    CHECK(size == sizeof(other) && !memcmp(other, "null", size));
    OK(LaiueJsonFinish(&a, &size));
    CHECK(size == sizeof(data) && !memcmp(data, "{\"a\":0}", size));
}

LAIUE_TEST_ENTRY(JsonTestEntryPoint)
{
    const LaiueJsonServiceV1 *api = LaiueJsonGetStaticServiceV1();
    const LaiueModuleApiV1 *module = LaiueJsonGetStaticModuleApiV1();
    CHECK(module && !module->descriptor.requiresCount && module->descriptor.providesCount == 1u);
    CHECK(api && api->abiVersion == LAIUE_JSON_SERVICE_ABI_VERSION_1 &&
          api->structSize >= sizeof(*api) && api->init && api->beginObject && api->beginArray &&
          api->end && api->key && api->string && api->boolean && api->nullValue && api->i64 &&
          api->u64 && api->number && api->finish);
    Capacity(api);
    Strings();
    Numbers();
    Depth();
    InvalidCalls();
    BufferRanges();
    SpecialBytes();
    MixedUtf8();
    IndependentWriters();
    LAIUE_TEST_SUCCESS();
}
