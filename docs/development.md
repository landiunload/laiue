# Разработка laiue

[Прикладной SDK](applications.md) описывает подключение сервисов, обработку отказов
и границы между движком и правилами приложения.

## Локальная проверка

Канонические границы — Windows x86_64 с полным графическим набором,
Linux x86_64/ARM64 core и macOS arm64/x86_64 core. Нужны CMake 4.2+,
MSVC/clang-cl на Windows, GCC/Clang на Linux либо AppleClang на macOS.
Матрица и зависимости описаны в
[docs/portability.md](portability.md).

В Developer PowerShell перед конфигурацией MSVC установите UTF-8.
При несовпадении кодировки вывода `/showIncludes` с сохранённым префиксом
Ninja может пропустить изменения заголовков. Если `ninja -t deps` показывает
ноль зависимостей у файла с локальными заголовками, пересоздайте конфигурацию
с `cmake --fresh --preset windows-msvc` и пересоберите проект.

```powershell
chcp.com 65001 | Out-Null
cmake --preset windows-msvc
cmake --build --preset windows-msvc-debug --parallel
ctest --preset windows-msvc-debug --parallel

cmake --build --preset windows-msvc-release --parallel
ctest --preset windows-msvc-release --parallel

pwsh -NoProfile -File tools/check_architecture.ps1
git diff --check
```

Для оптимизаций сравнивайте одинаковые сборки и проверяйте результат
на нескольких нагрузках. Включайте короткие и длинные задачи, обычные
и неблагоприятные входы, один и несколько потоков, когда это применимо.
Показывайте медиану, разброс и расход памяти по сценариям отдельно.
Разбирайте замедления до слияния, даже если в среднем стало быстрее.

Для диагностики задержек очереди и долговечной записи запускайте установленный
SDK-потребитель с подробным выводом, например:

```sh
ctest --preset linux-gcc-release -R '^laiue.install.consumer$' -V
```

При наличии KV и очереди задач строка `kv_queue_timing_ms` показывает:
`submit_to_start` (включая вызов submit), `worker` (весь callback),
`kv_commit` (сумма вложенных вызовов commit),
`finish_to_collect` (от конца callback до получения результата, включая join)
и `total` (от начала submit до получения результата). Все значения в
миллисекундах монотонного времени. Это диагностика одного успешного
запуска, не порог по времени; сравнивайте повторные запуски на одинаковом
хранилище и сборке. Она не выделяет отдельно внутреннюю синхронизацию
журнала и не заменяет профиль производительности.

Для проверки запуска рабочих потоков используйте `laiue_task_queue_start_benchmark`.
Делите `create_ns` и `total_ns` на `passes`. Первый столбец времени охватывает
создание очереди. Второй включает также отправку задач, ожидание завершения,
получение и проверку ответов и освобождение очереди. Стоимость работы уже
запущенных потоков измеряет `laiue_task_queue_benchmark`.

Для сравнения очереди сроков с перебором соберите `laiue_deadline_benchmark`
в Release с `LAIUE_BUILD_BENCHMARKS=ON`. Стенд проверяет каждое событие
после прогрева и двух проходов в разном порядке. В каждом шаге он переносит
таймер и читает ближайший срок либо извлекает первый таймер и ставит его
снова. Делите `scan_ns` и `indexed_ns` на `operations`. Размер очереди
с массивом мест указан в `queue_bytes`. Для нескольких таймеров проверьте
и простой перебор. Создание очереди и обработчики в замер не входят.

Для оценки параллельной долговечной записи независимых KV-хранилищ
соберите `laiue_queued_kv_benchmark` в Release при
`LAIUE_BUILD_BENCHMARKS=ON`. Стенд использует четыре отдельных файла,
по 16 транзакций на файл, значение 64 байта или 64 КиБ. Сравниваются
прямой последовательный вызов (`workers=0`) и очередь с 1, 2 или 4
потоками. Границы транзакций, входные данные и проверка восстановления
одинаковы во всех вариантах. Каждое живое хранилище принадлежит одной
задаче, общий доступ к одному KV не измеряется.

`total_ns` включает создание хранилищ, запись, закрытие, постановку
задач и получение результатов. `sum_commit_ns` — сумма времени вызовов
commit всех рабочих потоков (при параллельной записи может быть больше
`total_ns`); `max_job_ns` — время самого долгого callback. Создание очереди,
проверка содержимого после повторного открытия и удаление файлов не входят
в измерение. Запускайте исполняемый файл из каталога на измеряемом накопителе,
например в корне рабочего дерева; журнал создаётся в текущем рабочем каталоге.
Не смешивайте результаты tmpfs и файловой системы на блочном устройстве.
Повторяйте замеры без сторонней нагрузки: масштабирование зависит от
файловой системы и самих операций синхронизации, а не только от числа потоков.

Для проверки преобразований `UInt128` соберите цель `laiue_uint128_benchmark`
в Release. Стенд проверяет результат и выводит CSV для каждой длины от 1 до 39,
смеси длин и ошибочных входов. Разделите `parse_ns` и `format_ns` на
`operations`, чтобы получить наносекунды на один вызов.

Для `clang-cl` используйте `windows-clang` из x64 VS Developer shell. Linux
core проверяется реальной Linux-сборкой:

```sh
cmake --preset linux-gcc
cmake --build --preset linux-gcc-release --parallel
ctest --preset linux-gcc-release --parallel
```

Официальный Linux CI выполняет те же команды на нативных Ubuntu 26.04
runners x86_64 и ARM64 (GCC 15, Clang 23) и в контейнере Alpine 3.24 (musl).
macOS workflow назначает отдельные jobs Apple Silicon и Intel:

```sh
cmake --preset macos-clang-arm64
cmake --build --preset macos-clang-arm64-release --parallel
ctest --preset macos-clang-arm64-release --parallel --no-tests=error

# На Intel host/runner:
cmake --preset macos-clang-x86_64
cmake --build --preset macos-clang-x86_64-release --parallel
ctest --preset macos-clang-x86_64-release --parallel --no-tests=error
```

Диагностический preset `linux-gcc-asan` добавляет ASan/UBSan; неопределённое
поведение, включая `float-cast-overflow`, завершает тест ошибкой. Configure
выполняется один раз на toolchain; Debug и Release выбираются build/test
preset с соответствующим суффиксом.

Разборщики внешних данных (картинки, звук, модели, zlib, манифесты,
сохранения) проверяются
фаззерами libFuzzer в preset `linux-clang-fuzz`. CTest повторяет на них
семена из `tests/fuzz/corpus`, где лежат и входы, однажды ронявшие
разборщик; долгий поиск запускается самим фаззером:

```sh
cmake --preset linux-clang-fuzz
cmake --build --preset linux-clang-fuzz-debug --parallel --target laiue_fuzzers
ctest --preset linux-clang-fuzz-debug --parallel
build/linux-clang-fuzz/bin/Debug/laiue_fuzz_sound -max_total_time=600 \
    fuzz-corpus/sound tests/fuzz/corpus/sound
```

Найденный фаззером вход, который ронял код, добавляется в
`tests/fuzz/corpus/<цель>` вместе с исправлением.

Статический анализ `clang-tidy` (bugprone, clang-analyzer, performance,
portability) идёт в CI отдельным job-ом и не допускает ни одного
предупреждения. Локально нужна compile database:

```sh
cmake --preset linux-vulkan-offscreen -B build/tidy \
    -DCMAKE_C_COMPILER=clang -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build/tidy --config Debug --parallel
run-clang-tidy -p build/tidy -quiet "$PWD/src/.*[.]c$"
```

Код под `__ANDROID__` и ветки ARM64 CI проверяет так же по базе
`android-arm64-shared` (preset с `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON` и NDK из
`ANDROID_NDK_HOME`), а код только для Windows — по базе `windows-clang`. На
Windows в Developer PowerShell с LLVM 23 в стандартном каталоге:

```powershell
cmake --preset windows-clang -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build --preset windows-clang-debug --parallel
python "$env:ProgramFiles\LLVM\bin\run-clang-tidy" -p build/windows-clang -quiet `
    -clang-tidy-binary "$env:ProgramFiles\LLVM\bin\clang-tidy.exe" `
    "^$([regex]::Escape("$PWD\src\")).*[.]c$"
```

`run-clang-tidy` на Windows сравнивает фильтр с путями через обратную косую
черту, поэтому путь к `src` экранирован.

Находку исправляют, а не подавляют. Отключённые проверки и причины
перечислены в `.clang-tidy`; точечный `NOLINT` допустим только с пояснением.

Публичная проверка внешней статической core-границы запускается отдельно:

```sh
cmake --preset linux-external-port-smoke
cmake --build --preset linux-external-port-smoke-release --parallel
ctest --preset linux-external-port-smoke-release --parallel --no-tests=error
```

Она проверяет контракт superbuild, но не заменяет закрытый toolchain и запуск
на консольном hardware.

Тесты живут в `tests/` и регистрируются в CTest. Аудио-тест может вернуть
125 и быть отмечен пропущенным, если в Windows отсутствует Media Foundation.
Упавший тест или бенчмарк печатает код исключения или сигнала, адрес и
цепочку вызовов (`tests/test_runtime.c`) и завершается так же, как без
отчёта, поэтому CTest видит прежний итог. На Windows кадр записан как
`модуль+смещение`; функцию по нему в Debug-сборке того же коммита находит
`llvm-symbolizer --relative-address --obj=<модуль> <смещение>`. Под
санитайзерами отчёт пишут они сами.
Новый platform boundary нельзя считать подтверждённым только по syntax
check: нужен реальный link и запуск релевантных тестов.

Всё закреплённое в CI должно быть на новейшем стабильном выпуске. Еженедельный
workflow `Versions` сравнивает компиляторы, SDK, пакеты Android и GitHub Actions
с тем, что вышло, и краснеет только он сам: чужой новый выпуск не должен
останавливать обычные PR. Вручную то же самое делает
`python tools/check_versions.py`. Доступность архивов LLVM для Windows
проверяется отдельно для x64 и ARM64, поскольку их публикуют в разное время.

## Архитектурные правила

- Новая зависимость объявляется в каноническом
  `src/<category>/<module>/CMakeLists.txt` (либо в самостоятельном
  `src/<module>/CMakeLists.txt` для platform/audio/ui/numeric).
- Production `.c` компилируется ровно в одном модуле; общие исходники не
  копируются между targets.
- Нижний модуль не включает заголовки верхнего. Допустимый граф проверяет
  `tools/check_architecture.ps1`.
- Win32/POSIX API разрешены только в `src/platform` и специализированных
  backend-файлах. Переносимые модули (`content`, `mesh`, `mod`, `physics`,
  `runtime`, `world`) включают лишь стандартные заголовки C и интринсики
  процессора; это тоже проверяет `tools/check_architecture.ps1`, потому что
  проверка графа модулей видит только `"..."`-включения и обращение прямо
  в системный API через угловые скобки пропускает.
- Графический слой собирается по выбранному бэкенду рендера, а не по
  платформе: `LAIUE_RENDER_BACKEND` даёт `D3D12` либо `VULKAN`, и состав
  модулей у них разный. Заголовки в SDK ставятся по собранным целям, а не
  по флагу `LAIUE_BUILD_GRAPHICS`.
- Разбор чужих форматов живёт в общей внутренней `media_support`, а не
  копируется между движком и инструментами: PNG, GIF, JPEG, WAV и MP3
  читает одна реализация, и её же проверяют тесты. Выбор декодера по
  сигнатуре тоже её дело: `ImageInspect` с `ImageDecode` для картинок и
  `SoundInspect` с `SoundDecodeSamples` для звука — единственные места,
  где перечислен набор форматов.
- Табличные данные формата, которые не выводятся формулой (таблицы
  Хаффмана MP3, окно синтеза, границы полос), берутся из открытой
  публикации стандарта. Такие данные обязаны быть сверены между двумя
  независимыми источниками, снабжены записью о происхождении прямо в
  заголовке и проверены в тесте по свойствам, а не по контрольной сумме:
  полнота префиксного кода, покрытие набора значений, точность кратных.
  Сторонний код при этом не заимствуется — заимствуются числа стандарта,
  и зависимостей у движка по-прежнему нет. Декодеры собственные — сторонних
  зависимостей у движка по-прежнему нет. В SDK инструменты не
  устанавливаются, а их символы не входят в ABI модулей.
- `UNIX` не используется как синоним Linux: Darwin и внешние консольные
  adapters имеют собственные реализации и capability checks.
- `world` и `physics` не выполняют platform I/O и не выбирают ОС через
  `#ifdef`.
- `mod` не включает игровые, сетевые, scene или render interfaces: прикладные
  возможности публикуются узкими versioned service tables.
- Крупную библиотеку делят на внутренние `.c/.h`, если новой подсистеме не
  нужен самостоятельный жизненный цикл и отдельный публичный C API.
- CMake options, include paths, definitions и linker flags target-scoped.
- Configure/build не меняют source tree.
- Каждый буфер и handle имеет одного владельца и явную release-функцию.
  Потребитель не освобождает память allocator-ом из другой DLL/SO.
- Fixed-step и другие горячие пути не содержат allocation, файлового I/O и
  покадрового logging.
- Отладочные средства получают роль `DIAGNOSTICS` и не попадают в Release;
  это проверяет `laiue.build.release_hygiene`
  (см. [диагностика](diagnostics.md)).
- Оптимизация требует повторяемого измерения до и после.

## Mobile

- Android ARM64 проверяется NDK r30 build-only job; iOS ARM64 — Xcode 26
  unsigned link job с deployment target 15.0. Ни один из них не заменяет
  устройство, APK/IPA, Vulkan/Metal и lifecycle tests.
- Android walk дополнительно запускается в x86_64 emulator Android 17 с Vulkan:
  поворот, HOME/resume, кадры и сохранение состояния игры. Эмулятор не заменяет
  ARM64-телефон. Предупреждения внешнего emulator/SwiftShader сохраняются
  в artifacts и перечисляются в общем отчёте.
- Mobile application обязан передать явный app-container root каталогу
  содержимого; executable directory там намеренно недоступен как default.
- Нативные моды на mobile отключены. Data-only packs проходят отдельную
  store policy review; произвольные shader scripts/source не обещаются.

## Закрытые консоли

- Публичный репозиторий содержит только platform-agnostic contracts и точку
  подключения внешнего adapter.
- SDK, toolchain files, proprietary headers, libraries, hardware commands и
  закрытая документация не добавляются в этот репозиторий или публичный CI.
- Консольную поддержку подтверждает только закрытая нативная сборка и запуск
  на официальном dev/test hardware; mock adapter подтверждает лишь границы.
- Политики native mods, shader packs, storage и пользовательского содержимого
  не переносятся с PC по предположению: их определяет документация платформы.
- Self-hosted console runner не исполняет код из pull request. В него попадает
  только одобренный commit защищённой ветки через закрытый integration repo.
- До появления закрытой нативной сборки и запуска Xbox, PlayStation и
  Nintendo считаются не заявленными платформами, даже если mock проходит.

## Контракт World

- `WorldCreate(NULL)` всегда создаёт пустой базовый слой.
- Непустой `WorldBaseProvider` обязан предоставить `getBlock`.
- `fillRegion`, если задан, заполняет каждый элемент документированной
  раскладки и возвращает корректную классификацию области.
- Provider `context` принадлежит приложению, живёт дольше `World` и не
  освобождается движком.
- Provider callbacks thread-safe: чтение и meshing могут идти параллельно.
- `BlockType` 0 — воздух; значения 1–255 непрозрачны для `world`.
- Правка, равная базовому значению provider, не должна оставлять лишний
  sparse override.
- `WorldApplyBlockBatch` либо публикует весь набор и новый revision, либо не
  меняет ничего.

`WorldRebase` вызывается только после остановки streaming, meshing и других
пользователей локальных координат. Сначала готовятся все allocations, затем
вызывается provider callback, и только после его успеха переключается
состояние. Ошибка callback сохраняет прежние origin, blocks и revision.

World origin не заменяет render origin. До преобразования во `float` позиция
чанка вычитается из близкого к камере локального начала. В шейдеры не
передаются `InfiniteCoord` и большие абсолютные значения.

## Контракт physics

- Интегратор приложения использует fixed step и стабильный порядок тел.
- Один simulation step читает неизменяемый snapshot world/collider callbacks.
- Динамические коллайдеры имеют уникальный ненулевой `stableId`; callback не
  возвращает усечённую выборку как успешную.
- Перед шагом приложение вызывает `VoxelBodyLocalRangeIsResolved` и при
  необходимости синхронно rebases `World` и все локальные тела.
- Изменение collision arithmetic проверяет общий reference hash, повторный
  прогон, rebased schedule, границы чанков и resting-contact drift.
- Linux ARM64 уже подтвердил тот же hash отдельным Docker-запуском. Каждая
  новая OS/architecture/toolchain комбинация всё равно требует собственного
  нативного запуска; результат Linux ARM64 не заменяет macOS ARM64.

## Контракт модов

- Нативный мод — доверенный in-process код; path validation не называется
  sandbox.
- Мод включает standalone `mod_api.h`, не линкуется с внутренними DLL/SO и
  запрашивает только versioned services.
- Registry сервисов не меняется, пока моды загружаются, выгружаются или
  активны. Service implementation живёт до завершения `unload`.
- Worker threads мода останавливаются и join-ятся внутри `unload` до закрытия
  dynamic library.
- `LoadMany` получает явный детерминированный порядок приложения; discovery
  никогда не означает автоматическое выполнение найденного кода.

## Публичный API и совместимость

- Публичные функции отмечаются правильным `LAIUE_<MODULE>_API` из
  `src/api.h`.
- Публичная структура получает несовместимое изменение только вместе с
  обновлением версии API; новые расширяемые структуры используют
  `structSize` либо отдельный versioned descriptor.
- Внутренние ABI одной сборки могут меняться синхронно, но установленные
  headers и libraries должны соответствовать друг другу.
- Дисковые форматы little-endian, versioned и bounded. Новая несовместимая
  раскладка получает новую версию.
- Рантайм вправе писать в каталог содержимого только собственный кэш и
  только рядом с исходником, из которого кэш собран (`stone.png` даёт
  `stone.png.lt`). Файл, положенный человеком, не переписывается, имя
  кэша не может занять его место, запись атомарна, а её неудача не
  считается ошибкой загрузки: каталог бывает доступен только на чтение.
  Свежесть определяет отпечаток исходника внутри самого кэша — размер и
  время изменения, — а не сравнение дат двух файлов: исходник при
  проверке не читается, иначе кэш терял бы смысл. Точным такой отпечаток
  не является, и это записано там, где кэш описан.
- Свой формат ищется последним, а не первым: он запасной путь на случай,
  когда исходника нет, он повреждён или движку не по зубам. Иначе файл,
  собранный однажды, навсегда заслонил бы обновлённый рядом исходник.
  Порядок переопределяется файлом `formats.txt` рядом с `active.txt`, и
  он задаёт приоритет, а не белый список: формат, которого в нём нет,
  остаётся доступным — просто позже, чтобы забытая строка не прятала
  содержимое.
- Reader проверяет magic, version, count, offset, overflow и точный размер до
  allocation или индексирования.
- Неизвестная версия отклоняется явно; частично разобранный файл не меняет
  активное состояние.

## Переносимость и безопасность

- Внутренние пути используют UTF-8 и `/`; platform boundary отвечает за
  native representation.
- Указатели, `wchar_t` и native structs не сериализуются.
- Имя из внешнего файла проверяется до построения пути. Запрещены traversal,
  symlink/reparse escape и ASCII case-collision.
- Windows no-CRT изменение проверяется по imports готового бинарника, а не
  только успешной компиляцией.
- Linux ABI проверяется отдельно для используемой libc; glibc и musl
  artifacts не смешиваются.
- Любой внешний размер и offset проверяется до арифметики, allocation и
  обращения к памяти.
- Структура, которую тут же заполняют, создаётся одним designated
  initializer, а не обнулением `*p = (T){0}` с записью полей следом:
  MSVC 19.52.37025 для ARM64 сохраняет часть такого обнуления после этих
  записей и стирает их.
- Исправление ошибки получает минимальный regression test, который падал до
  исправления.

## Изменения и generated-файлы

- Сначала запускайте самый узкий релевантный тест, затем platform build и
  полный CTest.
- Не маскируйте предупреждения глобальным отключением.
- Для затронутых C/H-файлов применяйте `.clang-format`; не форматируйте весь
  проект вместе с функциональным изменением.
- `src/graphics/render/generated/*.h` — checked-in shader fallback. Обычная сборка
  создаёт headers в binary tree; fallback обновляется только явной командой
  и проверяется diff.
- Изменение `shaders/*.hlsl` проверяется компиляцией всех затронутых entry/
  profile и сравнением generated fallback.
- Workflow Actions закрепляются полным commit SHA; floating action refs в
  release workflow запрещены.
- Новая внешняя зависимость требует закреплённой версии, проверки hash,
  лицензии, notices и сборки на каждой затронутой ABI.
- Обычный configure не загружает файлы из интернета.
- Коммиты содержат только описание изменения: без `Co-Authored-By`,
  `Signed-off-by`, ссылок на сессии и других служебных подписей. Git-теги
  не создаются. После интеграции проверяются сообщения всей истории `main`
  и отсутствие локальных и удалённых тегов.

## Документация

При изменении контракта обновляйте ближайший документ вместо дублирования
деталей в нескольких местах:

- [архитектура](architecture.md)
- [переносимость](portability.md)
- [архитектура содержимого](content_architecture.md)
- [форматы содержимого](content_formats.md)
- [шейдерпаки](shaderpacks.md)
- [текстурпаки](texturepacks.md)
- [моды](modding.md)
- [физика](physics.md)
- [сохранения](persist.md)
- [навигация](navigation.md)
- [сетевой транспорт](net.md)
- [диагностика и чистота релиза](diagnostics.md)
- [аудио](audio.md)

[CONTRIBUTING.md](../CONTRIBUTING.md) ведёт к этому полному набору правил. Editor/agent-
specific файлы ссылаются сюда и не копируют правила.
