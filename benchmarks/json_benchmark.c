/* Time complete documents at exact capacity and with size-only output.
 * The reference bytes, verification and checksum stay outside the timer. */
#include "benchmark_csv.h"
#include "json/json_service.h"
#include "platform/system.h"

#include <string.h>

enum
{
    EventCount = 64
};
static char text[8192];
static size_t textSize;
static char expected[6u * sizeof(text) + 2u];
static char output[1024u * 1024u];

typedef void (*Document)(const LaiueJsonServiceV1 *, LaiueJsonWriterV1 *);

#define SPAN(s) (s), sizeof(s) - 1u

static void State(const LaiueJsonServiceV1 *api, LaiueJsonWriterV1 *w)
{
    api->beginObject(w);
    api->key(w, SPAN("ok"));
    api->boolean(w, true);
    api->key(w, SPAN("offset"));
    api->i64(w, INT64_MIN);
    api->key(w, SPAN("last"));
    api->u64(w, UINT64_MAX);
    api->end(w);
}

static void Events(const LaiueJsonServiceV1 *api, LaiueJsonWriterV1 *w)
{
    api->beginArray(w);
    for (uint32_t i = 0u; i < EventCount; ++i)
    {
        api->beginObject(w);
        api->key(w, SPAN("id"));
        api->u64(w, i);
        api->key(w, SPAN("event"));
        api->string(w, SPAN("pickup \"coin\""));
        api->key(w, SPAN("gain"));
        api->number(w, SPAN("1.25"));
        api->end(w);
    }
    api->end(w);
}

static void LongString(const LaiueJsonServiceV1 *api, LaiueJsonWriterV1 *w)
{
    api->string(w, text, textSize);
}

static void Measure(const char *scenario, Document writeDocument, const char *reference,
                    size_t length)
{
    const LaiueJsonServiceV1 *api = LaiueJsonGetStaticServiceV1();
    LaiueJsonWriterV1 writer = {.structSize = sizeof(writer)};
    const size_t count = sizeof(output) / (length + 1u);
    if (!count || !api)
        LaiueTestRuntimeExit(1);
    uint64_t checksum = 0u;
    for (unsigned measure = 0u; measure < 2u; ++measure)
    {
        memset(output, 0x7f, sizeof(output));
        size_t produced = 0u;
        const uint64_t start = PlatformMonotonicNanoseconds();
        for (size_t i = 0u; i < count; ++i)
        {
            char *buffer = measure ? NULL : output + i * (length + 1u);
            if (api->init(&writer, buffer, measure ? 0u : length) != LAIUE_JSON_OK)
                LaiueTestRuntimeExit(2);
            /* The writer latches the first error until the next init. */
            writeDocument(api, &writer);
            size_t written = 0u;
            if (api->finish(&writer, &written) != LAIUE_JSON_OK)
                LaiueTestRuntimeExit(3);
            produced += written;
        }
        const uint64_t elapsed = PlatformMonotonicNanoseconds() - start;
        if (produced != count * length)
            LaiueTestRuntimeExit(4);
        if (!measure)
        {
            for (size_t i = 0u; i < count; ++i)
            {
                const char *bytes = output + i * (length + 1u);
                if (memcmp(bytes, reference, length) != 0 || bytes[length] != 0x7f)
                    LaiueTestRuntimeExit(5);
            }
            /* The same document checksum identifies both runs. */
            for (size_t i = 0u; i < length; ++i)
                checksum = checksum * 31u + (uint8_t)output[i];
        }
        LaiueTestRuntimeWrite(scenario);
        BenchmarkColumn(measure);
        BenchmarkColumn(sizeof(writer));
        BenchmarkColumn(length);
        BenchmarkColumn(count);
        BenchmarkColumn(elapsed);
        BenchmarkColumn(checksum);
        LaiueTestRuntimeWrite("\n");
    }
}

static void Repeat(const char *scenario, const char *plain, size_t size, const char *escaped,
                   size_t encoded)
{
    if (!size || size > sizeof(text) || encoded > 6u * size)
        LaiueTestRuntimeExit(6);
    const size_t count = sizeof(text) / size;
    textSize = count * size;
    expected[0] = '"';
    for (size_t i = 0u; i < count; ++i)
    {
        memcpy(text + i * size, plain, size);
        memcpy(expected + 1u + i * encoded, escaped, encoded);
    }
    expected[1u + count * encoded] = '"';
    Measure(scenario, LongString, expected, 2u + count * encoded);
}

LAIUE_TEST_ENTRY(JsonBenchmarkEntryPoint)
{
    LaiueTestRuntimeWrite(
        "scenario,measure_only,writer_bytes,document_bytes,documents,total_ns,checksum\n");
    Measure("state", State,
            SPAN("{\"ok\":true,\"offset\":-9223372036854775808,"
                 "\"last\":18446744073709551615}"));

    static const char prefix[] = "{\"id\":";
    static const char suffix[] = ",\"event\":\"pickup \\\"coin\\\"\",\"gain\":1.25}";
    size_t used = 0u;
    expected[used++] = '[';
    for (uint32_t i = 0u; i < EventCount; ++i)
    {
        if (i)
            expected[used++] = ',';
        memcpy(expected + used, SPAN(prefix));
        used += sizeof(prefix) - 1u;
        if (i >= 10u)
            expected[used++] = (char)('0' + i / 10u);
        expected[used++] = (char)('0' + i % 10u);
        memcpy(expected + used, SPAN(suffix));
        used += sizeof(suffix) - 1u;
    }
    expected[used++] = ']';
    Measure("events", Events, expected, used);

    static const char utf8[] = "caf\xc3\xa9 \xe6\x9d\xb1 \xf0\x9f\x8c\x8d";
    Repeat("ascii", SPAN("abcd"), SPAN("abcd"));
    Repeat("utf8", SPAN(utf8), SPAN(utf8));
    static const char cyrillic[] = "\xd0\xb8\xd0\xb3\xd1\x80\xd0\xb0";
    static const char mixed[] =
        "caf\xc3\xa9 on the north side of the main square, across from the station. ";
    Repeat("cyrillic", SPAN(cyrillic), SPAN(cyrillic));
    Repeat("mixed", SPAN(mixed), SPAN(mixed));
    Repeat("lines", SPAN("the party reached the northern gate\n"),
           SPAN("the party reached the northern gate\\n"));
    Repeat("escaped", SPAN("\"\\/\0\b\f\n\r\t\x1f"),
           SPAN("\\\"\\\\/\\u0000\\b\\f\\n\\r\\t\\u001f"));
    LAIUE_TEST_SUCCESS();
}
