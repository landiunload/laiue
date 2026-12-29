#include "csv/csv_service.h"
#include "test_runtime.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

static const char *sample;

static void Check(bool passed, const char *message)
{
    if (!passed)
    {
        LaiueTestRuntimeWrite(message);
        LaiueTestRuntimeWrite(sample);
        LaiueTestRuntimeExit(1);
    }
}

#define CHECK(expr) Check((expr), "CSV line " LAIUE_TEST_STRINGIFY(__LINE__) ": " #expr "\n")
#define BOM "\xef\xbb\xbf"

typedef struct Fixture
{
    LaiueCsvParserV1 parser;
    char bytes[17];
    LaiueCsvFieldV1 fields[4];
    const char *expected;
    bool cancel;
    bool reenter;
} Fixture;

/* In expected output only, | separates fields and # terminates each row. */
static bool Row(void *context, const LaiueCsvFieldV1 *fields, uint32_t count)
{
    Fixture *f = context;
    CHECK(count > 0u && count <= 3u);
    if (f->reenter)
    {
        f->reenter = false;
        CHECK(LaiueCsvFeed(&f->parser, "x", 1u) == LAIUE_CSV_BUSY);
        CHECK(LaiueCsvFinish(&f->parser) == LAIUE_CSV_BUSY);
        CHECK(LaiueCsvInit(&f->parser, ',', f->bytes, 16u, f->fields, 3u, Row, f) ==
              LAIUE_CSV_BUSY);
    }
    for (uint32_t i = 0u; i < count; ++i)
    {
        const char *start = f->expected;
        while (*f->expected != '\0' && *f->expected != '|' && *f->expected != '#')
            ++f->expected;
        CHECK(*f->expected == (i + 1u == count ? '#' : '|'));
        CHECK(fields[i].size == (size_t)(f->expected - start));
        if (fields[i].size != 0u)
            CHECK(fields[i].data != NULL && memcmp(fields[i].data, start, fields[i].size) == 0);
        ++f->expected;
    }
    return !f->cancel;
}

static void Parse(const char *name, char delimiter, const char *input, size_t size,
                  const char *expected, uint32_t status, size_t offset, uint32_t capacity)
{
    sample = name;
    Fixture f = {.parser = {.structSize = sizeof(f.parser)}};
    f.cancel = status == LAIUE_CSV_CANCELLED;
    f.bytes[capacity] = '!';
    /* Reuse the parser after both success and failure. Try all two-chunk
     * splits, then stream one byte at a time from the same input address. */
    for (size_t split = 0u; split <= size + 1u; ++split)
    {
        f.expected = expected;
        f.reenter = split > size;
        CHECK(LaiueCsvInit(&f.parser, delimiter, f.bytes, capacity, f.fields, 3u, Row, &f) ==
              LAIUE_CSV_OK);
        uint32_t result = LAIUE_CSV_OK;
        if (split <= size)
        {
            result = LaiueCsvFeed(&f.parser, input, split);
            if (result == LAIUE_CSV_OK)
                result = LaiueCsvFeed(&f.parser, input + split, size - split);
        }
        else
        {
            char byte = 0;
            for (size_t i = 0u; i < size && result == LAIUE_CSV_OK; ++i)
            {
                byte = input[i];
                result = LaiueCsvFeed(&f.parser, &byte, 1u);
            }
        }
        if (result == LAIUE_CSV_OK)
            result = LaiueCsvFinish(&f.parser);
        CHECK(result == status && *f.expected == '\0' && f.parser.offset == offset);
        CHECK(LaiueCsvFinish(&f.parser) == status);
        CHECK(LaiueCsvFeed(&f.parser, "x\n", 2u) ==
              (status == LAIUE_CSV_OK ? LAIUE_CSV_INVALID : status));
        CHECK(f.parser.offset == offset && f.bytes[capacity] == '!');
        CHECK(f.fields[3].data == NULL && f.fields[3].size == 0u);
    }
}

#define GOOD(sep, text, rows)                                                                      \
    Parse(#text "\n", sep, text, sizeof(text) - 1u, rows, LAIUE_CSV_OK, sizeof(text) - 1u, 16u)
#define BAD(text, rows, error, offset)                                                             \
    Parse(#text "\n", ',', text, sizeof(text) - 1u, rows, LAIUE_CSV_##error, offset, 16u)

static void InvalidCalls(void)
{
    sample = "invalid calls\n";
    Fixture f = {.parser = {.structSize = sizeof(f.parser)}, .expected = "ab#"};
    CHECK(LaiueCsvFinish(&f.parser) == LAIUE_CSV_INVALID);
    CHECK(LaiueCsvFeed(NULL, NULL, 0u) == LAIUE_CSV_INVALID);
    CHECK(LaiueCsvInit(&f.parser, ',', (char *)f.fields, 16u, f.fields, 3u, Row, &f) ==
          LAIUE_CSV_INVALID);
    CHECK(LaiueCsvInit(&f.parser, ',', (char *)&f.parser, 16u, f.fields, 3u, Row, &f) ==
          LAIUE_CSV_INVALID);
    CHECK(LaiueCsvInit(&f.parser, '|', f.bytes, 16u, f.fields, 3u, Row, &f) == LAIUE_CSV_INVALID);
    CHECK(LaiueCsvInit(&f.parser, ',', f.bytes, 0u, f.fields, 3u, Row, &f) == LAIUE_CSV_INVALID);
    CHECK(LaiueCsvInit(&f.parser, ',', f.bytes, 16u, f.fields, 0u, Row, &f) == LAIUE_CSV_INVALID);
    CHECK(LaiueCsvInit(&f.parser, ',', f.bytes, 16u, f.fields, 3u, Row, &f) == LAIUE_CSV_OK);
    CHECK(LaiueCsvFeed(&f.parser, "a", 1u) == LAIUE_CSV_OK);
    CHECK(LaiueCsvFeed(&f.parser, NULL, 0u) == LAIUE_CSV_OK);
    CHECK(LaiueCsvFeed(&f.parser, NULL, 1u) == LAIUE_CSV_INVALID);
    CHECK(LaiueCsvFeed(&f.parser, "b", SIZE_MAX) == LAIUE_CSV_INVALID);
    CHECK(LaiueCsvFeed(&f.parser, &f.parser, 1u) == LAIUE_CSV_INVALID);
    CHECK(LaiueCsvFeed(&f.parser, f.fields, 1u) == LAIUE_CSV_INVALID);
    CHECK(LaiueCsvFeed(&f.parser, f.bytes, 1u) == LAIUE_CSV_INVALID);
    CHECK(f.parser.offset == 1u && LaiueCsvFeed(&f.parser, "b", 1u) == LAIUE_CSV_OK);
    CHECK(LaiueCsvFinish(&f.parser) == LAIUE_CSV_OK && *f.expected == '\0');
}

typedef struct Output
{
    char bytes[64];
    size_t size;
    uint32_t calls, stopAt;
} Output;

static bool Collect(void *context, const void *bytes, size_t size)
{
    Output *output = context;
    CHECK(bytes && size && size <= sizeof(output->bytes) - output->size);
    if (++output->calls == output->stopAt)
        return false;
    memcpy(output->bytes + output->size, bytes, size);
    output->size += size;
    return true;
}

static void RoundTrip(char delimiter, const LaiueCsvFieldV1 *fields, uint32_t count,
                      const char *encoded, size_t size, const char *decoded)
{
    sample = encoded;
    Output row = {0};
    CHECK(LaiueCsvWriteRow(delimiter, fields, count, Collect, &row) == LAIUE_CSV_OK);
    CHECK(row.size == size && memcmp(row.bytes, encoded, size) == 0);
    Parse(encoded, delimiter, row.bytes, size, decoded, LAIUE_CSV_OK, size, 16u);
    for (uint32_t stop = 1u; stop <= row.calls; ++stop)
    {
        Output partial = {.stopAt = stop};
        CHECK(LaiueCsvWriteRow(delimiter, fields, count, Collect, &partial) == LAIUE_CSV_CANCELLED);
        CHECK(partial.calls == stop && partial.size < size);
        CHECK(memcmp(partial.bytes, encoded, partial.size) == 0);
    }
}

#define FIELD(s) {s, sizeof(s) - 1u}
#define ROUND_TRIP(sep, fields, text, rows)                                                        \
    RoundTrip(sep, fields, sizeof(fields) / sizeof(fields[0]), text, sizeof(text) - 1u, rows)

static void Export(void)
{
    const LaiueCsvFieldV1 empty[] = {{NULL, 0u}};
    ROUND_TRIP(',', empty, "\r\n", "#");
    const LaiueCsvFieldV1 bom[] = {FIELD(BOM "x"), FIELD("a,b"), {NULL, 0u}};
    ROUND_TRIP(',', bom, "\"" BOM "x\",\"a,b\",\r\n", BOM "x|a,b|#");
    const LaiueCsvFieldV1 lines[] = {FIELD("a;b"), FIELD("q\"r"), FIELD("a\rb\nc")};
    ROUND_TRIP(';', lines, "\"a;b\";\"q\"\"r\";\"a\rb\nc\"\r\n", "a;b|q\"r|a\rb\nc#");
    const char bounded[] = {'a', '\t', 'b'};
    const LaiueCsvFieldV1 tabs[] = {{bounded, sizeof(bounded)}, FIELD("\""), FIELD("a,b")};
    ROUND_TRIP('\t', tabs, "\"a\tb\"\t\"\"\"\"\ta,b\r\n", "a\tb|\"|a,b#");
    const LaiueCsvFieldV1 runs[] = {FIELD("\"\"a\"b\"\"")};
    ROUND_TRIP(',', runs, "\"\"\"\"\"a\"\"b\"\"\"\"\"\r\n", "\"\"a\"b\"\"#");

    sample = "reject entire row before output\n";
    Output output = {0};
    LaiueCsvFieldV1 invalid[] = {FIELD("ok"), FIELD("a\0b")};
    CHECK(LaiueCsvWriteRow(',', invalid, 2u, Collect, &output) == LAIUE_CSV_MALFORMED);
    invalid[1].data = NULL;
    CHECK(LaiueCsvWriteRow(',', invalid, 2u, Collect, &output) == LAIUE_CSV_INVALID);
    CHECK(LaiueCsvWriteRow(',', NULL, 1u, Collect, &output) == LAIUE_CSV_INVALID);
    CHECK(LaiueCsvWriteRow(',', empty, 0u, Collect, &output) == LAIUE_CSV_INVALID);
    CHECK(LaiueCsvWriteRow('|', empty, 1u, Collect, &output) == LAIUE_CSV_INVALID);
    CHECK(LaiueCsvWriteRow(',', empty, 1u, NULL, NULL) == LAIUE_CSV_INVALID);
    CHECK(!output.calls);
}

LAIUE_TEST_ENTRY(CsvTestEntryPoint)
{
    sample = "static service\n";
    const LaiueCsvServiceV1 *api = LaiueCsvGetStaticServiceV1();
    const LaiueModuleApiV1 *module = LaiueCsvGetStaticModuleApiV1();
    CHECK(api && api->abiVersion == LAIUE_CSV_SERVICE_ABI_VERSION_1 &&
          api->structSize >= sizeof(*api) && api->init && api->feed && api->finish);
    CHECK(LaiueCsvServiceV1HasWriter(api, sizeof(*api)));
    CHECK(!LaiueCsvServiceV1HasWriter(api, LAIUE_CSV_SERVICE_V1_READER_SIZE));
    LaiueCsvServiceV1 legacy = *api;
    legacy.structSize = LAIUE_CSV_SERVICE_V1_READER_SIZE;
    CHECK(!LaiueCsvServiceV1HasWriter(&legacy, sizeof(legacy)));
    CHECK(module && !module->descriptor.requiresCount && module->descriptor.providesCount == 1u);
    InvalidCalls();
    Export();
    Parse("tiny BOM\n", ',', BOM "x", 4u, "x#", LAIUE_CSV_OK, 4u, 1u);
    Parse("tiny prefix\n", ',', "\xef\xbbX", 3u, "", LAIUE_CSV_LIMIT, 1u, 1u);
    Parse("tiny EOF\n", ',', "\xef\xbb", 2u, "", LAIUE_CSV_LIMIT, 1u, 1u);
    GOOD(',', "", "");
    GOOD(',', BOM, "");
    GOOD(',', "\xef", "\xef#");
    GOOD(',', "\xef\xbb", "\xef\xbb#");
    GOOD(',', "\xef,\xef\xbbX," BOM, "\xef|\xef\xbbX|" BOM "#");
    GOOD(',', "\xef\xbbX\r\n", "\xef\xbbX#");
    GOOD(',', "\r\n\n\r", "###");
    GOOD(',', "\"\"", "#");
    GOOD(',', ",\"\",", "||#");
    GOOD(',', BOM "\"a,b\",\"c\"\"d\"\r\n\xd0\xaf,\xf0\x9f\x8c\x8d",
         "a,b|c\"d#\xd0\xaf|\xf0\x9f\x8c\x8d#");
    GOOD(';', "\"a\r\nb\rc\n\";x,y\ra;;\n", "a\r\nb\rc\n|x,y#a||#");
    GOOD('\t', "a\t\"b\tc\"\t", "a|b\tc|#");
    GOOD(',', "12345678,12345678,\n\"123456789012345\"\"\"",
         "12345678|12345678|#123456789012345\"#");
    BAD("a,b,c,d", "", LIMIT, 5u);
    BAD(",,,", "", LIMIT, 2u);
    BAD(BOM "12345678901234567", "", LIMIT, 19u);
    BAD("a,\"1234567890123456\"", "", LIMIT, 18u);
    BAD("ok\nx\"y", "ok#", MALFORMED, 4u);
    BAD("\xef\xbb\"", "", MALFORMED, 2u);
    BAD(BOM "\"a\"b", "", MALFORMED, 6u);
    BAD("\"a\" ", "", MALFORMED, 3u);
    BAD("\"x", "", MALFORMED, 2u);
    BAD("a\0b", "", MALFORMED, 1u);
    BAD("\"a\0\"", "", MALFORMED, 2u);
    BAD("no\r\nmore", "no#", CANCELLED, 2u);
    BAD("eof", "eof#", CANCELLED, 3u);
    LAIUE_TEST_SUCCESS();
}
