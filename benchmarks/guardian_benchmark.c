/* Measure identical UI work directly and under the recovery menu. A single
 * pipe write after all measurement intervals keeps IPC out of every frame. */
#include "benchmark_csv.h"
#include "guardian_windows_fixture.h"
#include "ui/ui.h"

#include <psapi.h>

/* Cover more than the first few scheduler quanta after process startup. */
#define RECTS (32u * 1024u * 1024u)
#define SAMPLES 256u

static uint64_t MeasureFrames(UiContext *ui, uint32_t count, uint32_t frames);

static void RunGame(void)
{
    CheckHiddenDesktop(GetThreadDesktop(GetCurrentThreadId()));
    int argc = 0;
    wchar_t **args = CommandLineToArgvW(GetCommandLineW(), &argc);
    CHECK(args && argc == 5);
    if (!lstrcmpW(args[1], L"freeze"))
    {
        HWND window = CreateWindowExW(0, L"STATIC", GAME, WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0,
                                      240, 120, NULL, NULL, GetModuleHandleW(NULL), NULL);
        CHECK(window);
        WaitForSingleObject(GetCurrentProcess(), 20000u);
        ExitProcess(1u);
    }
    const uint32_t count = !lstrcmpW(args[1], L"small") ? 16u : 2048u;
    LocalFree((HLOCAL)args);
    static UiContext ui;
    MeasureFrames(&ui, count, 32u);
    const uint64_t startup = MeasureFrames(&ui, count, RECTS / count);
    const uint64_t steady = MeasureFrames(&ui, count, 3u * (RECTS / count));
    UiRelease(&ui);
    const uint64_t intervals[] = {startup, steady};
    DWORD written = 0;
    CHECK(
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), intervals, sizeof(intervals), &written, NULL) &&
        written == sizeof(intervals));
    ExitProcess(0u);
}

static uint64_t MeasureFrames(UiContext *ui, uint32_t count, uint32_t frames)
{
    const uint64_t start = PlatformMonotonicNanoseconds();
    for (uint32_t i = 0; i < frames; ++i)
    {
        CHECK(UiBegin(ui, 1280, 720, 0, 0, false, false, 0, 0.016f));
        for (uint32_t j = 0; j < count; ++j)
            UiRect(ui, (float)(j & 255u), (float)(i & 255u), 20, 10, 0, 0xff000000u | j);
        CHECK(ui->quadCount == count &&
              ui->quads[count - 1u].colorRGBA == (0xff000000u | (count - 1u)));
    }
    return PlatformMonotonicNanoseconds() - start;
}

static uint64_t CpuTime(HANDLE process)
{
    FILETIME created, exited, kernel, user;
    CHECK(GetProcessTimes(process, &created, &exited, &kernel, &user));
    return ((uint64_t)kernel.dwHighDateTime << 32u) + kernel.dwLowDateTime +
           ((uint64_t)user.dwHighDateTime << 32u) + user.dwLowDateTime;
}

static uint64_t Respond(HWND menu, WPARAM button, const wchar_t *title)
{
    wchar_t buffer[64];
    const uint64_t start = PlatformMonotonicNanoseconds();
    CHECK(PostMessageW(menu, WM_COMMAND, button, 0));
    for (;;)
    {
        /* The native title can briefly be empty while it is being replaced. */
        const int length = GetWindowTextW(menu, buffer, 64);
        const uint64_t ns = PlatformMonotonicNanoseconds() - start;
        CHECK(ns < 2000000000u);
        if (length && !lstrcmpW(buffer, title))
            return ns;
        CHECK(length || IsWindow(menu));
        PlatformCpuRelax();
    }
}

static void Frozen(void)
{
    HANDLE process = Start(L"freeze", false, NULL);
    HWND menu = Await(process, MENU);
    Await(process, GAME);
    PlatformSleepMilliseconds(200u);
    PROCESS_MEMORY_COUNTERS_EX memory = {0};
    CHECK(GetProcessMemoryInfo(process, (PROCESS_MEMORY_COUNTERS *)&memory, sizeof(memory)));
    uint64_t cpu = CpuTime(process);
    PlatformSleepMilliseconds(1000u);
    cpu = CpuTime(process) - cpu;
    CHECK(ShowWindowAsync(menu, SW_RESTORE));
    Respond(menu, 102u, CONFIRM);
    Respond(menu, 103u, MENU);
    static uint64_t open[SAMPLES], cancel[SAMPLES];
    for (uint32_t i = 0; i < SAMPLES; ++i)
    {
        open[i] = Respond(menu, 102u, CONFIRM);
        cancel[i] = Respond(menu, 103u, MENU);
    }
    Respond(menu, 102u, CONFIRM);
    const uint64_t start = PlatformMonotonicNanoseconds();
    CHECK(PostMessageW(menu, WM_COMMAND, 104u, 0));
    CHECK(Finish(process) == 124u);
    const uint64_t quit = PlatformMonotonicNanoseconds() - start;
    LaiueTestRuntimeWrite("scenario,idle_cpu_ns,private_bytes,working_set_bytes,shutdown_ns\nidle");
    BenchmarkColumn(cpu * 100u);
    BenchmarkColumn(memory.PrivateUsage);
    BenchmarkColumn(memory.WorkingSetSize);
    BenchmarkColumn(quit);
    LaiueTestRuntimeWrite("\nscenario,open_ns,cancel_ns\n");
    for (uint32_t i = 0; i < SAMPLES; ++i)
    {
        LaiueTestRuntimeWrite("menu");
        BenchmarkColumn(open[i]);
        BenchmarkColumn(cancel[i]);
        LaiueTestRuntimeWrite("\n");
    }
}

LAIUE_TEST_ENTRY(GuardianBenchmarkEntryPoint)
{
    if (IsGame())
        RunGame();
    HDESK original;
    HDESK desktop = Prepare(&original);
    LaiueTestRuntimeWrite(
        "scenario,rects,initial_frames,guarded,initial_ns,steady_frames,steady_ns,process_ns\n");
    for (uint32_t pass = 0; pass < 13u; ++pass)
    {
        for (uint32_t count = 16u; count <= 2048u; count *= 128u)
        {
            for (uint32_t side = 0; side < 2u; ++side)
            {
                const bool direct = (pass & 1u) == side;
                HANDLE input, output;
                CHECK(CreatePipe(&input, &output, NULL, 0u) &&
                      SetHandleInformation(output, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT));
                const uint64_t start = PlatformMonotonicNanoseconds();
                CHECK(Finish(Start(count == 16u ? L"small" : L"large", direct, output)) == 0u);
                const uint64_t elapsed = PlatformMonotonicNanoseconds() - start;
                CloseHandle(output);
                uint64_t intervals[2];
                DWORD length;
                CHECK(ReadFile(input, intervals, sizeof(intervals), &length, NULL) &&
                      length == sizeof(intervals) && intervals[0] && intervals[1] &&
                      intervals[0] + intervals[1] <= elapsed);
                CloseHandle(input);
                if (pass)
                {
                    LaiueTestRuntimeWrite("ui");
                    BenchmarkColumn(count);
                    BenchmarkColumn(RECTS / count);
                    BenchmarkColumn(direct ? 0u : 1u);
                    BenchmarkColumn(intervals[0]);
                    BenchmarkColumn(3u * (RECTS / count));
                    BenchmarkColumn(intervals[1]);
                    BenchmarkColumn(elapsed);
                    LaiueTestRuntimeWrite("\n");
                }
            }
        }
    }
    Frozen();
    Cleanup(original, desktop);
    LAIUE_TEST_SUCCESS();
}
