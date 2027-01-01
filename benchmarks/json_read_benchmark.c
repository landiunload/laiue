/* Time validation and event delivery separately, without file I/O. */
#include "benchmark_csv.h"
#include "json/json_service.h"
#include "platform/system.h"

#include <string.h>

static char document[16384], scratch[sizeof(document)];
#define SPAN(s) (s), sizeof(s) - 1u

typedef struct Trace
{
    uint64_t count, checksum;
} Trace;

static bool Collect(void *context, const LaiueJsonEventV1 *event)
{
    Trace *trace = context;
    ++trace->count;
    trace->checksum = trace->checksum * 31u + event->kind + event->size + event->depth;
    if (event->size)
        trace->checksum = trace->checksum * 31u + (uint8_t)event->data[0] +
                          (uint8_t)event->data[event->size - 1u];
    return true;
}

static void Measure(const char *scenario, const char *input, size_t length, size_t events,
                    size_t workspace)
{
    const LaiueJsonServiceV1 *api = LaiueJsonGetStaticServiceV1();
    const size_t count = ((size_t)2u * 1024u * 1024u) / length;
    char *buffer = workspace ? scratch : NULL;
    Trace reference = {0};
    size_t offset = 0u;
    if (!api || !LaiueJsonServiceV1HasReader(api, api->structSize) ||
        api->read(input, length, buffer, workspace, Collect, &reference, &offset) !=
            LAIUE_JSON_OK ||
        reference.count != events || offset != length)
        LaiueTestRuntimeExit(1);
    for (unsigned deliver = 0u; deliver < 2u; ++deliver)
    {
        const uint64_t start = PlatformMonotonicNanoseconds();
        for (size_t i = 0u; i < count; ++i)
        {
            Trace trace = {0};
            const uint32_t status =
                api->read(input, length, buffer, workspace, deliver ? Collect : NULL, &trace, NULL);
            if (status ||
                (deliver && (trace.count != events || trace.checksum != reference.checksum)))
                LaiueTestRuntimeExit(2);
        }
        const uint64_t elapsed = PlatformMonotonicNanoseconds() - start;
        LaiueTestRuntimeWrite(scenario);
        BenchmarkColumn(deliver);
        BenchmarkColumn(length);
        BenchmarkColumn(deliver ? workspace : 0u);
        BenchmarkColumn(events);
        BenchmarkColumn(count);
        BenchmarkColumn(elapsed);
        BenchmarkColumn(reference.checksum);
        LaiueTestRuntimeWrite("\n");
    }
}

static void Text(const char *name, const char *pattern, size_t size, size_t decoded)
{
    const size_t n = (sizeof(document) - 2u) / size;
    document[0] = '"';
    for (size_t i = 0u; i < n; ++i)
        memcpy(document + 1u + size * i, pattern, size);
    document[1u + n * size] = '"';
    Measure(name, document, 2u + n * size, 1u, n * decoded);
}

LAIUE_TEST_ENTRY(JsonReadBenchmarkEntryPoint)
{
    LaiueTestRuntimeWrite(
        "scenario,deliver,document_bytes,scratch_bytes,events,documents,total_ns,checksum\n");
    Measure("state",
            SPAN("{\"ok\":true,\"offset\":-9223372036854775808,\"last\":18446744073709551615}"), 8u,
            0u);
    static const char item[] = "{\"id\":42,\"event\":\"pickup \\\"coin\\\"\",\"gain\":1.25},";
    size_t used = 0u;
    document[used++] = '[';
    for (unsigned i = 0u; i < 128u; ++i)
    {
        memcpy(document + used, SPAN(item));
        used += sizeof(item) - 1u;
    }
    document[used - 1u] = ']';
    Measure("events", document, used, 128u * 8u + 2u, 13u);
    Text("ascii", SPAN("inventory"), 0u);
    Text("utf8", SPAN("caf\xc3\xa9 \xe6\x9d\xb1 \xf0\x9f\x8c\x8d"), 0u);
    static const char cyrillic[] = "\xd0\xb8\xd0\xb3\xd1\x80\xd0\xb0";
    static const char mixed[] =
        "caf\xc3\xa9 on the north side of the main square, across from the station. ";
    Text("cyrillic", SPAN(cyrillic), 0u);
    Text("mixed", SPAN(mixed), 0u);
    Text("lines", SPAN("the party reached the northern gate\\n"), 36u);
    Text("escapes", SPAN("\\\"\\\\\\/\\b\\f\\n\\r\\t\\u0000\\uD83C\\uDF0D"), 13u);
    LAIUE_TEST_SUCCESS();
}
