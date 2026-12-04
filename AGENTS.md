# AGENTS.md — Sandbox (Xash3D FWGS)

Песочница в духе GMod на базе Xash3D FWGS / hlsdk-portable. Цель текущей
стадии — укрепить фундамент (физика, инструменты, архитектура), не добавляя
геймплейных режимов.

## Репозитории и каталоги

- `~/XASH/hlsdk-portable` — этот репозиторий: серверная (`dlls/`) и клиентская
  (`cl_dll/`) игровые библиотеки.
- `~/XASH/xash3d-fwgs` — движок. Пересобирается отдельно, только если меняется
  движок; игровые библиотеки от него не зависят.
- `~/XASH/game_build` — неуправляемый git-ом каталог сборки: бинарник движка,
  `run.sh`, `run_dedicated.sh` и игровой каталог `sandbox/` с ассетами.
- `~/XASH/game_build/tools` — python-генераторы ассетов (не часть hlsdk).

## Сборка и деплой

Jolt Physics (v5.2.0) нужен до первой сборки серверной библиотеки. Он не
коммитится (`3rdparty/JoltPhysics/` в `.gitignore`), собирается один раз:

```sh
mkdir -p 3rdparty && git clone --depth 1 --branch v5.2.0 \
  https://github.com/jrouwe/JoltPhysics.git 3rdparty/JoltPhysics
cmake -S 3rdparty/JoltPhysics/Build -B 3rdparty/JoltPhysics/Build/Linux_Release \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
  -DBUILD_SHARED_LIBS=OFF -DUSE_SSE4_2=ON -DUSE_AVX=OFF -DUSE_AVX2=OFF \
  -DUSE_AVX512=OFF -DENABLE_ALL_WARNINGS=OFF -DINTERPROCEDURAL_OPTIMIZATION=OFF
cmake --build 3rdparty/JoltPhysics/Build/Linux_Release -j$(nproc)
```

LuaJIT 2.1 (GC64, FFI отключён на этапе компиляции) и sol2 лежат в
`3rdparty/lua/` и собираются через CMake-драйвер:

```sh
tools/build_lua.sh
```

`tools/build.sh` вызывает его автоматически, если нет
`3rdparty/lua/luajit/src/libluajit.a`. Нужен установленный `cmake` (или
`CMAKE=/path/to/cmake`).

```sh
cd ~/XASH/hlsdk-portable
./waf configure -8 -T release   # один раз (64-bit release)
./waf build
```

Артефакты:

- `build/dlls/hl_amd64.so` → `game_build/sandbox/dlls/hl_amd64.so`
- `build/cl_dll/client_amd64.so` → `game_build/sandbox/cl_dlls/client_amd64.so`
- `game/skill.cfg` → `game_build/sandbox/skill.cfg` (штатный баланс
  `sk_healthkit*`, урона оружия и здоровья монстров; без него все `sk_*`
  остаются нулевыми).
- `game/delta.lst` → `game_build/sandbox/delta.lst`: расширяет `eflags` до
  8 бит (флаг `EFLAG_SBOX_PROP`) и добавляет `entity_state_t.velocity`,
  чтобы клиент мог плавно экстраполировать пропы между тиками физики.
  Файл обязателен и для сервера, и для клиента — не удалять.

Единая команда сборки, деплоя и smoke-теста:

```sh
tools/build.sh              # build + deploy + dedicated smoke test
tools/build.sh --no-smoke   # только build + deploy
XASH_GAME_BUILD=/path tools/build.sh
```

Smoke-тест поднимает dedicated-сервер на `+map test +port 27099` и ждёт в логе
`player server started`. `Host_Error` или отсутствие маркера — ошибка.

Расширенный headless-тест (selftest + стресс + прекеш + парсинг крашей):

```sh
python3 tools/test_sandbox.py
python3 tools/test_sandbox.py --keep-log   # сохранить лог сервера
python3 tools/test_lua.py                  # autorun / hooks / timers / watchdog / lua_reload / lua_run
```

Скрипт выставляет `SBOX_TEST_MODE=1`; сервер после загрузки карты детерминированно
прогоняет `sbox_selftest`, затем `sbox_stress 80 15`, печатает маркеры
`[sbox] selftest PASS`, `[sbox] stress ...` и `[sbox] test-final ...`, после чего
завершается. Дополнительно проверяются `[phys] Jolt ready`, BSP-меш карты и
`phys_ms > 0`. Ненулевой exit code — при любом `Host_Error`/краше или провале проверок.

`menu_amd64.so` в `sandbox/cl_dlls/` собирается движком, а не этим
репозиторием — не перезаписывать.

## Запуск

```sh
cd ~/XASH/game_build
./run.sh              # клиент, главное меню
./run_dedicated.sh    # dedicated, карта test
```

## Архитектура песочницы

### Сервер (`dlls/`)

- `sandbox_prop.h/.cpp` — `CPropSandbox` целиком: спавн/think/урон/удаление,
  хуки `OnPhysgun*`, счётчики пропов и аксессоры `SBox_GetPropBody`/
  `SBox_SetPropBody`.
- `sandbox_system.h/.cpp` — менеджер песочницы: прекеш `spawnlist.txt`,
  per-player лимиты и Undo, спавн пропов/NPC/оружия, cleanup, статистика,
  selftest/стресс и обработка клиентских команд.
- `sandbox_events.h/.cpp` — шина событий `OnPropRemoved`, `OnPropFrozen`,
  `OnPlayerDisconnect`. `physics_world` подписывается на неё и не включает
  `sandbox_system.cpp`; UI/метрики получают состояние через сеть/команды.
- `sandbox_lua.h` + `lua/` — серверный LuaJIT 2.1 (GC64) + sol2. Публичный
  заголовок не включает Lua/sol2; реализация разбита на `lua/lua_core.cpp`
  (состояние, песочница, allocator и лимит памяти, watchdog, команды),
  `lua_math.cpp`, `lua_ents.cpp`, `lua_hooks.cpp`, `lua_timers.cpp`.
  Автозагрузка `lua/autorun/`, хук-система, `ents.Create`/`ents.SpawnProp`/
  `ents.GetAll`/`ents.FindByClass`, безопасные handle-обёртки
  `entindex + serialnumber`. `SBox_Lua_Start` вызывается из
  `SBox_WorldPrecache`, `SBox_Lua_Think` — из `StartFrame`,
  `SBox_Lua_Shutdown` — из `ServerDeactivate`.
- `physgun_controller.h/.cpp` — захват/перемещение/вращение/заморозка и всё
  состояние физгана. Явная машина состояний (`SEARCH`/`HOLD`/`FREEZE`),
  точка захвата хранится в локальных координатах пропа (не уезжает при
  вращении), дистанция сглаживается, заморозка по ПКМ отпускает проп и
  позволяет сразу взять следующий, пока ЛКМ зажата (замороженный проп под
  прицелом пропускается до нового клика). `weapon_physgun.cpp` — тонкая
  оболочка: регистрация класса, модели/анимации, отправка `PhysgunBeam`
  (режим, цель, дистанция, точка захвата в локальных координатах),
  делегирование в контроллер.
- `physics_world.h/.cpp` — Jolt Physics spike за `sbox_physics`:
  - `SBOX_UNITS_TO_METERS = 0.025` (40 юнитов = 1 м), оси GoldSrc Z-up без
    переворота, гравитация `(0, 0, -9.81)`;
  - статическая коллизия карты: BSP-меш из surface/surfedge/vertex
    (`GET_MODEL_PTR`, при недоступности — чтение `maps/<mapname>.bsp`);
    если меша нет — страховочный пол на `Z = -1024`;
  - динамические боксы пропов, fixed-step 1/60 с аккумулятором (до 4
    субшагов), синхронизация `pev->origin/angles` с `SET_ORIGIN`;
  - физган удерживает тело critically damped пружиной через `AddForce`
    (жёсткость 200, демпфирование 28, макс. ускорение 260 м/с², макс.
    скорость 20 м/с). Масса влияет на отклик: тяжёлые пропы отстают и
    медленнее вращаются. Угловая скорость разгоняется с ограничением, а не
    выставляется мгновенно. При отпускании сохраняется скорость пружины
    (до 800 ед/с) — этого достаточно, чтобы бросить проп, но искусственного
    импульса нет. Заморозка переключает `EMotionType::Static/Dynamic`.
  При `sbox_physics 0` тот же закон пружины считается в GoldSrc-единицах
  (`sandbox_prop.cpp`). Дополнительно отдаёт
  `Phys_GetBodyCount`/`Phys_GetLastStepMs` для `sbox_stats` и HUD.

### Клиент (`cl_dll/`)

- `spawnmenu.cpp` + `CHudSpawnMenu` (`hud.h`) — Q-меню: вкладки
  Props/NPC/Weapons/Tools, поиск по имени/пути, фильтр по категориям из
  путей моделей, виртуальный курсор, Undo/Cleanup/Reload.
- `ui/` — переиспользуемые виджеты: `CUiContext` (масштабирование от
  разрешения), `CUiPanel`, `CUiList`, `CUiButton`. Новые экраны собирать из
  них, а не рисовать примитивы напрямую.
- `hud_modern.cpp` + `CHudModern` — компактный HUD: здоровье/броня в
  нижнем левом углу, оружие/патроны — в правом, без верхней полосы слотов.
  Метрики FPS/props/physics ms включаются клиентским cvar `sbox_metrics`
  (по умолчанию 0) и приходят серверным сообщением `SboxStats`.
  Штатные `CHudHealth`/`CHudAmmo::Draw` отключены.
- `input.cpp` — роутинг ввода: Q-меню перехватывает клавиши, колесо мыши
  управляет дистанцией физгана (когда физган активен), при `E`+ЛКМ камера
  фиксируется для вращения; движение на время вращения обнуляется, а
  `PlayerUse` не срабатывает (иначе E открывал бы двери).
- `hl/hl_objects.cpp` — клиентский рендер луча `PhysgunBeam`: режимы
  search/hold/freeze-flash, привязка к точке захвата через локальный offset,
  локальный поиск трассируется каждый кадр, дистанция уходит в HUD. В режиме
  HOLD сервер присылает натяжение пружины: луч утолщается, светлеет, в нём
  появляется яркое белое ядро, а скорость прокрутки растёт.
- `entity.cpp` — клиентское сглаживание `prop_sandbox`: сервер двигает
  Jolt-тела только на тиках физики, а рендер идёт чаще, поэтому позиция и
  углы экстраполируются от времени последнего реального изменения с
  использованием `velocity` и `avelocity` (последняя передаётся в
  `entity_state_t.basevelocity`). Флаг `EFLAG_SBOX_PROP` ставится сервером.
- `hud_modern.cpp` — перекрестие меняет цвет и показывает скобки/дистанцию,
  пока физган держит луч; имя оружия — `PHYSGUN`.
- `lua/lua_cl_surface.cpp` — тонкий мост `surface.*` / `draw.*` /
  `Material` / `render.SetScissorRect`: `pfnFillRGBABlend` для прямоугольников,
  `pTriAPI` (`TRI_POLYGON`) для линий/полигонов, `pfnPIC_Load`/`pfnPIC_DrawTrans`
  (PNG/TGA/BMP; поля добавлены в `cl_enginefunc_t`) и `pfnSPR_*` (SPR),
  `pfnDrawConsoleString` для текста.
  Все `surface.Draw*` — no-op вне `HUDPaint`; шрифты идут через движковый
  `DrawConsoleString` (внешний TTF-растеризатор не подключается).
- `lua/lua_cl_gui.cpp` — `gui.EnableScreenClicker` / `IsScreenClickerVisible`,
  виртуальный курсор из raw look (как Q-меню), `input.IsMouseDown` /
  `input.IsKeyDown`, `GUIMousePressed/Released/Wheeled`,
  `OnSpawnMenuOpen/Close`, `OnContextMenuOpen/Close`; UI блокирует камеру и
  атаку в `CL_CreateMove`, но оставляет WASD. Состояние сбрасывается на
  дисконнекте, смене карты и `lua_reload_cl`.

## Cvars и команды

Сервер:

| Имя | По умолчанию | Назначение |
|---|---|---|
| `sbox_maxprops` | 80 | пропов на игрока |
| `sbox_maxnpcs` | 15 | NPC на игрока |
| `sbox_spawndelay` | 0.15 | антиспам-задержка спавна, сек |
| `sbox_precache_limit` | 120 | сколько моделей из `spawnlist.txt` прекешить |
| `sbox_debug` | 0 | dev-режим: разрешает `gmod_stress` и подробные логи |
| `sbox_physics` | 1 | Jolt Physics (0 — GoldSrc-заглушка) |
| `sbox_physics_debug` | 0 | диагностика Jolt: 1 — подробный `sbox_modelcheck`, 2 — без compound-форм |
| `sbox_lua` | 1 | серверный Lua: 0 — не создавать состояние и не грузить autorun |
| `sbox_test_mode` | 0 | headless-прогон selftest+stress (ставится `SBOX_TEST_MODE=1`) |

Клиентский cvar: `sbox_metrics` (1 — показывать FPS/props/physics ms).

Клиентские команды: `+spawnmenu` / `-spawnmenu` (Q), `+menu` / `-menu`
(alias), `+menu_context` / `-menu_context` (C), `gmod_undo` (Z),
`gmod_cleanup`, `gmod_reload_spawnlist`.

Серверные клиентские команды: `gmod_spawn <id>`, `gmod_spawn_npc <id>`,
`gmod_give <weapon>`, `gmod_undo`, `gmod_cleanup`, `gmod_stress [n]`,
`physgun_dist ±1`. `gmod_stress` — dev-команда: работает только при
`sbox_debug 1`.

Серверные консольные команды: `sbox_stats` (props/npcs/free edicts/physics
bodies/phys ms), `sbox_selftest` (детерминированный spawn → физган → undo →
cleanup), `sbox_stress [props] [npcs]` (по умолчанию 80/15), `sbox_modelcheck`
(спавн всех прекешнутых моделей на полу и проверка зазора до пола),
`lua_reload` (пересоздать `sol::state` и заново прогрузить autorun),
`lua_run <код>` (выполнить Lua-код из консоли) и `lua_mem` (текущий и
пиковый расход памяти Lua, лимит 256 MB). В `lua_run` консоль Xash
трактует `;` как разделитель команд; оберните сниппет в двойные кавычки,
чтобы выполнить несколько инструкций:
`lua_run "local v=Vector(1,2,3); print(v:Length())"`.

## Серверный Lua

- Автозагрузка: `lua/autorun/*.lua`, затем `lua/autorun/server/*.lua`
  (относительно каталога мода, сортировка по пути).
- `package.path` ограничен `<мод>/lua/?.lua;<мод>/lua/?/init.lua`.
- Запрещены `ffi`, `io`, `debug`, `os.execute/remove/rename/exit` и прочие
  файловые/процессные функции, `package.loadlib`, C-загрузчики модулей;
  из `os` остаются только `time`/`clock`. `dofile`/`loadfile` удалены.
  Глобальный `debug` всегда `nil`; C++ сохраняет ссылку на
  `debug.traceback` до очистки таблицы.
- Глобальные переменные `SERVER = true`, `CLIENT = false`, `CurTime()`
  (время сервера).
- Значения: `Vector(x,y,z)`, `QAngle(pitch,yaw,roll)` с операторами
  `+ - * / ==`, `tostring`; у `Vector` — `Length`, `Length2D`, `Normalize`,
  `Dot`, `Cross`; у `QAngle` — `Forward`, `Right`, `Up`.
- Сущности: `ents.Create(classname[, pos[, ang]])`,
  `ents.SpawnProp(model, pos, ang)`, `ents.GetAll()`,
  `ents.FindByClass(classname)` (фильтрация в C++, world и `FL_KILLME`
  исключены). Проп должен быть в `spawnlist.txt` (иначе `nil`). Методы:
  `IsValid`, `GetPos`, `SetPos`, `GetAngles`, `SetAngles`, `GetVelocity`,
  `SetVelocity`, `ApplyForceCenter`, `SetModel`, `Remove`, `GetIndex`,
  `GetClassname`, `IsPlayer`, `IsAlive`.
- Таймеры: `timer.Simple(delay, fn)`, `timer.Create(id, delay, repetitions,
  fn)` (`0` — бесконечно), `timer.Remove(id)`, `timer.Exists(id)`. Ошибка
  одного колбэка не ломает остальные таймеры и печатается с traceback.
- Хуки: `hook.Add(event, id, fn)`, `hook.Remove(event, id)`,
  `hook.Run(event, ...)`, `hook.GetTable([event])`. Сервер вызывает
  `Think` каждый кадр, `PlayerInitialSpawn(ply)` после первого спавна,
  `PlayerSpawn(ply)` в конце `CBasePlayer::Spawn`,
  `PlayerDisconnected(ply)` до очистки флагов и `EntityRemoved(ent)` в
  `UTIL_Remove` до `UpdateOnRemove()`/`FL_KILLME`.
- Сеть: `util.AddNetworkString(name)`, `net.Start(name[, unreliable])`,
  `net.Send(ply|table)`, `net.SendOmit(ply|table)`, `net.Broadcast()`,
  `net.Receive(name, fn)`, `net.SendToServer()` (клиент) и весь набор
  `net.Write*` / `net.Read*` (см. «Бинарный сетевой мост» ниже).
- Ошибки в хуках, таймерах, `lua_run` и autorun ловятся через
  `sol::protected_function` с сохранённым `debug.traceback`; в консоль
  печатается полный стек (файл, строка, цепочка вызовов). Одна упавшая
  функция не останавливает остальные.
- Память Lua ограничена 256 MB кастомным allocator'ом; при превышении
  Lua получает OOM-ошибку, сервер не падает. `lua_mem` показывает текущий
  и пиковый расход.
- Перед входом в Lua (хуки, `lua_run`, таймеры) включается watchdog:
  JIT отключается, `lua_sethook` с `LUA_MASKCOUNT` прерывает выполнение
  после 2 000 000 инструкций (`instruction limit exceeded`), после чего
  состояние остаётся рабочим.
- `sbox.version`, `sbox.mapname`, `sbox.log(msg)`, `sbox.curtime()`,
  `sbox.frametime()`, `sbox.maxentities()`; `print`/`Msg` перенаправлены в
  серверный лог.
- Handle сущности — только `(entindex, serialnumber)`, без `edict_t*` и
  `JPH::Body*`; валидность перепроверяется на каждом вызове.

### Бинарный сетевой мост Lua (`svc_luanet` / `clc_luanet`)

Транспорт live-в-движке, сериализация и `net.*` — в игровых библиотеках.

- **Движок (`xash3d-fwgs`)**: `engine/common/luanet.c/.h`; опкоды
  `svc_luanet = 54` / `clc_luanet = 6`; `pfnLuaNetRegister` / `pfnLuaNetSend`
  в `enginefuncs_t` и `cl_enginefunc_t`. Фрагментация и сборка до 64 КБ,
  надёжная/ненадёжная доставка, unicast/broadcast, token-bucket rate limiter
  на входящих на сервере, сброс состояния при дисконнекте и `CL_ClearState`.
  Формат кадра: `u16 msg_id, u8 part, u8 total, u32 size, u16 chunk_len`.
- **Сериализация (`hlsdk-portable/game_shared/`)**: `lua_bitbuf.h`
  (`sboxnet::BitWriter` / `BitReader`, без аллокаций на бит) и
  `lua_net_shared.h` (общий для сервера/клиента `WriteLuaValue` / `ReadLuaValue`).
  Поддержаны `Bit`, `Bool`, `Int`/`UInt` (1..32 бита), `Float`, `Double`,
  `String` (с `\0`), `Data`, `Vector`, `Angle`, `Entity` (`index + serial`),
  `Table` (глубина ≤ 16, элементов ≤ 4096, безопасный выход за границы буфера).
- **Канал**: первые 6 байт полезной нагрузки — `u16 channelId` + `u32 lenInBits`;
  `channelId == 0` — служебный канал синхронизации реестра
  (`util.AddNetworkString`, `ResetAll`, точная длина в битах);
  `channelId == 0xFFFF` — зарезервированный канал `LuaSync` (только
  сервер → клиент). Реестр сетевых строк ограничен `0xFFFE`.
- **LuaSync**: кадры `FILE`/`CHUNK`/`BATCH_END` идут надёжными payload'ами
  `svc_luanet`, поэтому фрагментацией и backpressure занимается netchan, а не
  игровая DLL. Батч отправляется ровно один раз; слепых повторных отправок
  нет. Косметические `PhysgunBeam` (30 Гц) и `SboxStats` (2 Гц) идут
  `MSG_BROADCAST` (unreliable), чтобы не забивать надёжный канал.
- **API**: серверный `dlls/lua/lua_netchan.cpp`, клиентский
  `cl_dll/lua/lua_cl_netchan.cpp`: `util.AddNetworkString` /
  `NetworkStringToID` / `NetworkIDToString`, `net.Start(name[, unreliable])`,
  `net.Send` / `SendOmit` / `Broadcast` / `SendToServer`, `net.Receive(name, cb)`,
  все `net.Write*` / `net.Read*`. `net.Receive` получает `len` в байтах
  (`payload_bits / 8`), как в GMod. Некорректные ширины (`bits` вне 1..32),
  строка > 65 535 байт, таблица сверх лимитов и unreliable-payload > 1100
  байт не портят поток: сообщение отменяется с записью в лог. Коллбэки
  `net.Receive` идут через `sol::protected_function` + `debug.traceback` +
  watchdog.
- Клиентский handle сущности — `SBoxLuaClEntity` (`Entity`, index + serial),
  прозрачно для `WriteEntity` / `ReadEntity` в обе стороны.

## Инварианты и подводные камни

- `SET_MODEL` нельзя вызывать для незакешированной модели. Перед спавном
  обязательна проверка `pfnModelIndex() > 0`.
- В Xash3D FWGS 64-bit `MAX_MODELS = 4096`; лимит прекеша 120 безопасен.
  Менять `sbox_precache_limit` только осознанно.
- `FIND_ENTITY_BY_STRING` в Xash возвращает world edict (не `NULL`) по
  завершении обхода — циклы обязаны делать `break` на `ENT(0)`.
- `pev->owner` у `prop_sandbox` намеренно `NULL`: иначе трассировка физгана и
  пули игнорируют проп. Владение хранится в `m_iOwnerIndex`.
- Undo хранит `EHANDLE` (с проверкой серийника): удалённые сущности и
  переиспользованные слоты не трогаются.
- Защищены worldspawn, игроки и сущности с `FL_KILLME`; cleanup/undo не должны
  удалять чужие или не-sandbox объекты.
- При удалении удерживаемого пропа физган обязан сбросить `EHANDLE`, не
  обращаясь к мёртвой сущности.
- Per-player массивы индексируются по `playerIdx` 1..32 (`SBOX_MAX_PLAYERS`).
  При дисконнекте `SBox_OnClientDisconnect` очищает состояние и снимает
  владение, чтобы новый игрок в том же слоте начал с нуля.

## Правила изменений

- Не менять сигнатуры `Phys_*` без необходимости: это контракт для Jolt.
- Не допускать обратной зависимости `physics_world` → `sandbox_system`.
  Доступ к `CPropSandbox` идёт через `sandbox_prop.h` и события
  `sandbox_events.h`; `SBox_GetPropBody`/`SBox_SetPropBody` объявлены там же.
- `sandbox_system`, `sandbox_prop`, `sandbox_events`, `physgun_controller`,
  `weapon_physgun` и `physics_world` собираются в `sandbox_core` с `-Wall`;
  новые файлы добавлять в список `sandbox_files` в `dlls/wscript`.
- `physics_world.cpp` компилируется с теми же Jolt-макросами и ISA-флагами,
  что `libJolt.a` (`JPH_DEBUG_RENDERER`, `JPH_PROFILE_ENABLED`,
  `JPH_OBJECT_STREAM`, `JPH_USE_*`, SSE4.2/FMA). Менять только вместе с
  пересборкой/настройкой Jolt, иначе ODR/ABI-краш.
- NPC в песочнице требуют `mp_allowmonsters 1`; менеджер выставляет это
  автоматически перед спавном NPC.
- Клиент не должен принимать игровую логику; сервер авторитетен.
- Геймплейные фичи (Toolgun-режимы, NPC-AI, транспорт) отложены до
  стабилизации физики. Сначала — фундамент. Серверный Lua — исключение: он
  уже введён как тонкий слой API над стабильными `ents`/`hook`/`Vector`.
- Сборка должна оставаться без новых предупреждений в изменённых файлах.
- Перед коммитом: `tools/build.sh` (сборка + smoke).

## Текущий этап

Этапы 0–2 закрыты, Q-меню переведено на `cl_dll/ui/`, добавлены поиск,
категории и вкладка Tools. Jolt Physics spike (Этап 4) реализован:
`physics_world.cpp` строит BSP-меш карты, симулирует пропы fixed-step и
синхронизирует их с GoldSrc-трейсами; `sbox_physics 0` возвращает заглушку.
Бинарный сетевой мост Lua (`svc_luanet` / `clc_luanet`, `BitWriter`/`BitReader`,
`util.AddNetworkString` и `net.*`) реализован и покрыт `tools/test_lua.py`.
Физган переведён на пружинный контроллер с локальной точкой захвата,
GMod-заморозкой и лучом по точке захвата; selftest покрывает пружину.
Натяжение видно по лучу; при отпускании сохраняется скорость пружины
(до 800 ед/с), искусственного импульса нет.
Далее: наполнение Toolgun (Этап 3), сеть/персистентность (Этап 5).
