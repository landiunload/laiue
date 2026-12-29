#include "config/config.h"
#include "test_runtime.h"

#include <stddef.h>

static void Check(bool condition, const char *message)
{
    if (!condition)
    {
        LaiueTestRuntimeWrite(message);
        LaiueTestRuntimeExit(1);
    }
}

#define CHECK(expr) Check((expr), "Config line " LAIUE_TEST_STRINGIFY(__LINE__) ": " #expr "\n")
#define VIEW(literal) ((LaiueConfigSliceV1){literal, sizeof(literal) - 1u})

static void Lines(void)
{
    static const char text[] = " \t# comment\r\n\t\r\n name \t= a=b #c \r\nlast";
    LaiueConfigSliceV1 rest = VIEW(text), line = {0}, key = {0}, value = {0};
    CHECK(LaiueConfigNextLine(&rest, &line) && line.data == text + 2u);
    CHECK(LaiueConfigEquals(line, "# comment"));
    CHECK(LaiueConfigNextLine(&rest, &line) && !line.size);
    CHECK(LaiueConfigNextLine(&rest, &line) && LaiueConfigSplit(line, '=', &key, &value));
    CHECK(key.data == line.data && LaiueConfigEquals(key, "name"));
    CHECK(value.data == line.data + 8u && LaiueConfigEquals(value, "a=b #c"));
    CHECK(!LaiueConfigEquals(key, "Name") && !LaiueConfigEquals(key, "nam"));
    CHECK(!LaiueConfigEquals(key, "names") && !LaiueConfigEquals(key, NULL));
    CHECK(LaiueConfigNextLine(&rest, &line) && LaiueConfigEquals(line, "last"));
    CHECK(!rest.size && !LaiueConfigNextLine(&rest, &line) && LaiueConfigEquals(line, "last"));

    static const char bounded[] = {'x', '=', 'y'};
    rest = (LaiueConfigSliceV1){bounded, sizeof(bounded)};
    CHECK(LaiueConfigNextLine(&rest, &line) && !rest.size);
    CHECK(LaiueConfigSplit(line, '=', &key, &value));
    CHECK(value.data == bounded + 2u && LaiueConfigEquals(value, "y"));
    rest = VIEW("\n");
    CHECK(LaiueConfigNextLine(&rest, &line) && !line.size && !rest.size);
}

static void Splits(void)
{
    LaiueConfigSliceV1 list = VIEW("  alpha : 2  , \t beta,   "), item = {0}, version = {0};
    CHECK(LaiueConfigSplit(list, ',', &item, &list));
    CHECK(LaiueConfigSplit(item, ':', &item, &version));
    CHECK(LaiueConfigEquals(item, "alpha") && LaiueConfigEquals(version, "2"));
    CHECK(LaiueConfigSplit(list, ',', &item, &list));
    CHECK(LaiueConfigEquals(item, "beta") && LaiueConfigEquals(list, ""));
    CHECK(!LaiueConfigSplit(item, ':', &item, &version));
    CHECK(LaiueConfigEquals(item, "beta") && LaiueConfigEquals(version, "2"));
    CHECK(LaiueConfigSplit(VIEW(" = "), '=', &item, &version) && !item.size && !version.size);
    CHECK(LaiueConfigEquals(LaiueConfigTrim(VIEW("\t \xc3\xa9\r")), "\xc3\xa9"));
    CHECK(LaiueConfigEquals(LaiueConfigTrim(VIEW(" \r\t")), ""));
}

static void Rejections(void)
{
    LaiueConfigSliceV1 rest = VIEW("a\nb=x\0y\nz"), line = {0};
    CHECK(LaiueConfigNextLine(&rest, &line));
    const LaiueConfigSliceV1 saved = rest;
    CHECK(!LaiueConfigNextLine(&rest, &line));
    CHECK(!LaiueConfigNextLine(&rest, &rest) && !LaiueConfigNextLine(&rest, NULL));
    CHECK(rest.data == saved.data && rest.size == saved.size && LaiueConfigEquals(line, "a"));
    CHECK(!LaiueConfigNextLine(NULL, &line));
    CHECK(!LaiueConfigSplit(rest, '=', &line, &line));
    CHECK(!LaiueConfigSplit(rest, '=', NULL, &line));
    CHECK(!LaiueConfigSplit(rest, '=', &line, NULL));
    CHECK(!LaiueConfigEquals(VIEW("a\0b"), "a"));
    LaiueConfigSliceV1 invalid = {NULL, 1u};
    CHECK(!LaiueConfigNextLine(&invalid, &line));
    CHECK(!LaiueConfigSplit(invalid, '=', &line, &rest));
    CHECK(!LaiueConfigEquals(invalid, "a"));
    CHECK(!LaiueConfigTrim(invalid).size);
}

static void Numbers(void)
{
    uint32_t number = 1u;
    CHECK(LaiueConfigParseU32(VIEW("0"), &number) && !number);
    CHECK(LaiueConfigParseU32(VIEW("00042"), &number) && number == 42u);
    CHECK(LaiueConfigParseU32(VIEW("4294967295"), &number) && number == UINT32_MAX);
    CHECK(!LaiueConfigParseU32(VIEW("1"), NULL));
    const LaiueConfigSliceV1 invalid[] = {
        VIEW(""),           VIEW("-1"),
        VIEW("+1"),         VIEW(" 5"),
        VIEW("5 "),         VIEW("1a"),
        VIEW("1\0"),        VIEW("4294967296"),
        VIEW("5000000000"), VIEW("999999999999999999999"),
        {NULL, 1u},
    };
    for (size_t i = 0u; i < sizeof(invalid) / sizeof(*invalid); ++i)
        CHECK(!LaiueConfigParseU32(invalid[i], &number) && number == UINT32_MAX);
}

LAIUE_TEST_ENTRY(ConfigTestEntryPoint)
{
    Lines();
    Splits();
    Rejections();
    Numbers();
    LAIUE_TEST_SUCCESS();
}
