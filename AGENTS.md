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

```sh
cd ~/XASH/hlsdk-portable
./waf configure -8 -T release   # один раз (64-bit release)
./waf build
```

Артефакты:

- `build/dlls/hl_amd64.so` → `game_build/sandbox/dlls/hl_amd64.so`
- `build/cl_dll/client_amd64.so` → `game_build/sandbox/cl_dlls/client_amd64.so`

Единая команда сборки, деплоя и smoke-теста:

```sh
tools/build.sh              # build + deploy + dedicated smoke test
tools/build.sh --no-smoke   # только build + deploy
XASH_GAME_BUILD=/path tools/build.sh
```

Smoke-тест поднимает dedicated-сервер на `+map test +port 27099` и ждёт в логе
`player server started`. `Host_Error` или отсутствие маркера — ошибка.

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

- `sandbox_system.h/.cpp` — менеджер песочницы: прекеш `spawnlist.txt`,
  per-player лимиты и Undo, спавн пропов/NPC/оружия, cleanup, обработка
  клиентских команд. Внутри также живёт `CPropSandbox` (пока не вынесен).
- `weapon_physgun.cpp` + `weapons.h` (`CPhysgun`, `WEAPON_PHYSGUN`) — физган:
  ЛКМ захват/притягивание, колесо — дистанция, `E`+мышь — вращение,
  ПКМ — заморозка. Состояние захвата хранится в оружии.
- `physics_world.h/.cpp` — абстракция физического мира. Сейчас заглушка,
  которая ведёт пул `PhysBody` (один на проп); симуляцию по-прежнему делает
  GoldSrc. Все `Phys_*` уже имеют финальные сигнатуры под Jolt.
- Хуки `CPropSandbox::OnPhysgun*` — единственное место, где проп общается с
  физикой/физганом. При интеграции Jolt менять нужно прежде всего их.

### Клиент (`cl_dll/`)

- `spawnmenu.cpp` + `CHudSpawnMenu` (`hud.h`) — Q-меню: вкладки
  Props/NPC/Weapons, виртуальный курсор, Undo/Cleanup/Reload.
- `hud_modern.cpp` + `CHudModern` — минималистичный HUD (здоровье, броня,
  патроны, слоты оружия, прицел). Штатные `CHudHealth`/`CHudAmmo::Draw`
  отключены.
- `input.cpp` — роутинг ввода: Q-меню перехватывает клавиши, колесо мыши
  управляет дистанцией физгана, при `E`+ЛКМ камера фиксируется для вращения.
- `hl/hl_objects.cpp` — клиентский рендер луча `PhysgunBeam`.

## Cvars и команды

Сервер:

| Имя | По умолчанию | Назначение |
|---|---|---|
| `sbox_maxprops` | 80 | пропов на игрока |
| `sbox_maxnpcs` | 15 | NPC на игрока |
| `sbox_spawndelay` | 0.15 | антиспам-задержка спавна, сек |
| `sbox_precache_limit` | 120 | сколько моделей из `spawnlist.txt` прекешить |

Клиентские команды: `+spawnmenu` / `-spawnmenu` (Q), `gmod_undo` (Z),
`gmod_cleanup`, `gmod_reload_spawnlist`.

Серверные клиентские команды: `gmod_spawn <id>`, `gmod_spawn_npc <id>`,
`gmod_give <weapon>`, `gmod_undo`, `gmod_cleanup`, `gmod_stress [n]`,
`physgun_dist ±1`.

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
  Доступ к `CPropSandbox` идёт через `SBox_GetPropBody`/`SBox_SetPropBody`.
- Клиент не должен принимать игровую логику; сервер авторитетен.
- Геймплейные фичи (Toolgun-режимы, NPC-AI, транспорт, Lua) отложены до
  стабилизации физики. Сначала — фундамент.
- Сборка должна оставаться без новых предупреждений в изменённых файлах.
- Перед коммитом: `tools/build.sh` (сборка + smoke).

## Текущий этап

Этап 0 — зафиксировать рабочую базу. Далее по плану: вынос `CPropSandbox` и
`PhysgunController` (Этап 1), тестовый стенд (Этап 2), UI-каркас (Этап 3),
Jolt (Этап 4), сеть/персистентность (Этап 5).
