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
    const char *expected;
    size_t remaining;
    uint32_t calls, stopAt;
} Output;

static bool Collect(void *context, const void *bytes, size_t size)
{
    Output *output = context;
    CHECK(bytes && size && size <= output->remaining);
    CHECK(memcmp(bytes, output->expected, size) == 0);
    if (++output->calls == output->stopAt)
        return false;
    output->expected += size;
    output->remaining -= size;
    return true;
}

static uint32_t CheckWrite(char delimiter, const LaiueCsvFieldV1 *fields, uint32_t count,
                           const char *encoded, size_t size)
{
    sample = encoded;
    Output row = {.expected = encoded, .remaining = size};
    CHECK(LaiueCsvWriteRow(delimiter, fields, count, Collect, &row) == LAIUE_CSV_OK);
    CHECK(!row.remaining);
    /* Reject each fragment in turn, checking every byte up to the refusal. */
    for (uint32_t stop = 1u; stop <= row.calls; ++stop)
    {
        Output partial = {.expected = encoded, .remaining = size, .stopAt = stop};
        CHECK(LaiueCsvWriteRow(delimiter, fields, count, Collect, &partial) == LAIUE_CSV_CANCELLED);
        CHECK(partial.calls == stop && partial.remaining);
    }
    return row.calls;
}

static void RoundTrip(char delimiter, const LaiueCsvFieldV1 *fields, uint32_t count,
                      const char *encoded, size_t size, const char *decoded)
{
    CheckWrite(delimiter, fields, count, encoded, size);
    Parse(encoded, delimiter, encoded, size, decoded, LAIUE_CSV_OK, size, 16u);
}

#define FIELD(s) {s, sizeof(s) - 1u}
#define ROUND_TRIP(sep, fields, text, rows)                                                        \
    RoundTrip(sep, fields, sizeof(fields) / sizeof((fields)[0]), text, sizeof(text) - 1u, rows)

static void ExportFragments(void)
{
    const LaiueCsvFieldV1 small[] = {FIELD(BOM "x"), FIELD("a,b"), FIELD("q\"r"), {NULL, 0u}};
    static const char compact[] = "\"" BOM "x\",\"a,b\",\"q\"\"r\",\r\n";
    CHECK(CheckWrite(',', small, 4u, compact, sizeof(compact) - 1u) == 1u);

    /* Alternate short fields and long spans, including a quoted one. */
#define CSV_BLOCK "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
#define CSV_PAGE CSV_BLOCK CSV_BLOCK CSV_BLOCK CSV_BLOCK
#define CSV_LONG CSV_PAGE CSV_PAGE CSV_PAGE CSV_PAGE "!"
    LaiueCsvFieldV1 mixed[] = {FIELD("a"), FIELD(CSV_LONG), FIELD("b,c"),
                               FIELD("q\"" CSV_LONG "\n"), FIELD("end")};
    static const char expected[] = "a," CSV_LONG ",\"b,c\",\"q\"\"" CSV_LONG "\n\",end\r\n";
#undef CSV_LONG
#undef CSV_PAGE
#undef CSV_BLOCK
    CheckWrite(',', mixed, 5u, expected, sizeof(expected) - 1u);

    sample = "reject invalid last field after long spans\n";
    Output output = {0};
    mixed[4].data = "ab\0";
    CHECK(LaiueCsvWriteRow(',', mixed, 5u, Collect, &output) == LAIUE_CSV_MALFORMED);
    mixed[4].data = NULL;
    CHECK(LaiueCsvWriteRow(',', mixed, 5u, Collect, &output) == LAIUE_CSV_INVALID);
    CHECK(!output.calls);
}

/* Sweep word ends, full rows, and the transition to streamed fields. */
static void ExportQuoteRuns(void)
{
    static char data[525], expected[2u * sizeof(data) + 7u];
    LaiueCsvFieldV1 fields[] = {{data, 0u}, {NULL, 0u}, {NULL, 0u}};
    expected[0] = '"';
    for (unsigned pass = 0u; pass < 2u; ++pass)
    {
        size_t used = 1u;
        for (uint32_t i = 0u; i < sizeof(data); ++i)
        {
            const char c = pass && i % 17u ? 'a' : '"';
            data[i] = c;
            expected[used++] = c;
            if (c == '"')
                expected[used++] = c;
            fields[0].size = i + 1u;
            memcpy(expected + used, "\"\r\n", 4u);
            CheckWrite(',', fields, 1u, expected, used + 3u);
            memcpy(expected + used, "\",,\r\n", 6u);
            CheckWrite(',', fields, 3u, expected, used + 5u);
        }
    }
}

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
    /* NUL in either full word or the final byte, after a valid prefix. */
    uint8_t binary[17];
    for (size_t i = 0u; i < sizeof(binary); ++i)
        binary[i] = i % 2u ? 0x80u : 1u;
    invalid[1] = (LaiueCsvFieldV1){(const char *)binary, sizeof(binary)};
    for (size_t i = 0u; i < sizeof(binary); ++i)
    {
        const uint8_t saved = binary[i];
        binary[i] = 0;
        CHECK(LaiueCsvWriteRow(',', invalid, 2u, Collect, &output) == LAIUE_CSV_MALFORMED);
        binary[i] = saved;
    }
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
    ExportFragments();
    ExportQuoteRuns();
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
    GOOD(';', "a,b\tc;\x80\xff\r\nx\ry", "a,b\tc|\x80\xff#x#y#");
    GOOD(',', "\"12345678\"\"abc\"\r\n", "12345678\"abc#");
    GOOD(',', "\"12345678\r\n,\t\x80\xffxy\"", "12345678\r\n,\t\x80\xffxy#");
    BAD("\"1234567\0q\"", "", MALFORMED, 8u);
    BAD("\"12345678\0\"", "", MALFORMED, 9u);
    BAD("\"12345678\r\n123456Z\"", "", LIMIT, 17u);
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
