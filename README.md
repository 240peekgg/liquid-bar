<div align="center">

# Liquid Bar — 240 Hz Vulkan Liquid Glass Dock & Notifications

### **~40 MB RAM (Dock) · 32 MB RAM (Notifications) · 14 MiB VRAM · 0% CPU в простое · Настоящее преломление стекла на GPU**

![RAM Dock](https://img.shields.io/badge/Dock%20RAM-~40%20MB%20Dirty-0ea5e9?style=for-the-badge)
![RAM Notify](https://img.shields.io/badge/Notify%20RAM-32%20MB%20Dirty-6366f1?style=for-the-badge)
![VRAM](https://img.shields.io/badge/VRAM-14%20MiB-10b981?style=for-the-badge)
![Idle CPU](https://img.shields.io/badge/Idle%20CPU-0.0%25-22c55e?style=for-the-badge)
![Refresh](https://img.shields.io/badge/Vulkan-240%20Hz%20Spring%20Physics-f59e0b?style=for-the-badge)
![KDE](https://img.shields.io/badge/KDE%20Plasma%206-Wayland-3b82f6?style=for-the-badge)

<br>

![Liquid Bar — Vulkan Liquid Glass Dock](assets/dock.png)

<br>

![Liquid Bar — Vulkan Liquid Glass Notifications](assets/notify.png)

</div>

---

Ультралёгкий **Liquid Glass** док-бар (`liquid-dock`) и демон уведомлений (`liquid-notify`) для **KDE Plasma 6 (KWin Wayland)** на чистом **C++20 / Wayland / Vulkan / PipeWire / Cairo**.

Настоящее преломление стекла в реальном времени (2-pass linear-light Gaussian blur + оптический бевел + 7-полосная хроматическая дисперсия + римлайт) работает прямо на GPU через Vulkan — **поддерживает живые/видео-обои и движущиеся окна за стеклом**, и выдаёт честные **240 Гц** с пружинной физикой и объёмосохраняющей «желейностью» в стиле iOS 26/27 Liquid Glass.

## Потребление ресурсов (реальный замер на `2560×1440 @ 240 Hz`, RTX 5060)

| Процесс | CPU (покой) | Чистая RAM (`Private_Dirty`) | С общими либами (`PSS`) | VRAM (GPU) | GPU (`SM`) |
| --- | ---: | ---: | ---: | ---: | ---: |
| **`liquid-dock`** *(Vulkan)* | **`0.00%`** | **`~40–77 MB`** *(40 MB покой)* | `103–122 MB` | **`14 MiB`** | **`0%`** |
| **`liquid-notify`** *(Vulkan)* | **`0.00%`** | **`32.4 MB`** | `56.4 MB` | **`14 MiB`** | **`0%`** |
| `plasmashell` *(для сравнения)* | `0.00%` | `116–320 MB` | `140–563 MB` | `121–753 MiB` | — |

---

## Что входит в репозиторий

1. **`liquid-dock`** (`dock/`) — Wayland `zwlr_layer_shell_v1` док-бар:
   - **Живое стекло на Vulkan + PipeWire** (`zkde_screencast_unstable_v1`) с реалтайм-преломлением обоев и окон под доком.
   - **Пружинная физика (`Spring1D`) + объёмосохраняющая желейность** (аналитический 2-го порядка осциллятор — идентичен на 60/144/240 Гц): выезд/скрытие дока, дыхание капсулы, увеличение иконок, мягкое нажатие, подскок запуска, инерционный тултип, контекстное меню и **перетаскивание иконок по доку (Drag-to-Reorder)** с пружинной раздвижкой соседей и автосохранением порядка.
   - **Умная логика окон, Fullscreen и `Meta+D`**:
     - Отличает развёрнутые (`Maximized`) окна от настоящего `Fullscreen` и borderless-игр.
     - Корректно работает со сворачиванием/разворачиванием (`org_kde_plasma_window_set_minimized_geometry`), `Alt+Tab` поверх fullscreen и показом рабочего стола (`Meta+D`).
   - **Показ дока поверх Fullscreen по клавише `Meta`**:
     - Нажатие `Meta` в полноэкранной игре/приложении выдвигает док поверх (`LAYER_OVERLAY`), временно разблокирует захваченную мышью игру и показывает системный курсор — **не сворачивая и не скрывая игру**. Повторное `Meta`, `Esc` или клик мимо дока возвращает управление обратно в игру.
   - **Многооконные приложения и живые превью-карточки**:
     - Индикаторные точки показывают количество открытых окон приложения (1–3 точки).
     - Наведение на иконку с 2+ окнами (через `550 мс`) открывает GPU-ускоренное Liquid Glass окно с живыми PipeWire-миниатюрами, кнопкой закрытия `×`, закрытием средней кнопкой мыши и плавным скроллом.
     - Колёсико мыши над иконкой быстро переключает окна приложения по кругу.
   - **Встроенный лаунчер приложений с поиском** (GPU-композитинг на 240 FPS, кнопки питания: Сон / Перезагрузка / Завершение работы, закрепление ПКМ).
   - **Встроенное окно настроек** (ПКМ по доку -> *Настройки дока…*) с live-применением и hot-reload конфига `~/.config/liquid-dock/config.ini`.

2. **`liquid-notify`** (`notify/`) — Wayland Liquid Glass демон уведомлений:
   - Полная реализация D-Bus спецификации `org.freedesktop.Notifications` (перехватывает уведомления от Telegram, Discord, браузеров, системы и т.д.).
   - Реалтайм Vulkan Liquid Glass карточки в правом нижнем углу (до 4 карточек одновременно) с иконками приложений, кликабельными action-кнопками и наследованием оптических настроек стекла из `~/.config/liquid-dock/config.ini`.

> Отдельные часы на рабочий стол (`liquid-clock`) вынесены в отдельный репозиторий — `liquid-dock` и `liquid-notify` полностью независимы, но сохраняют совместимость с ними через shared memory и ignore-список окон.

---

## Требования

- **KDE Plasma 6** на **Wayland** (`kwin_wayland` с поддержкой `zwlr_layer_shell_v1`, `org_kde_plasma_window_management`, `zkde_screencast_unstable_v1`)
- **Vulkan**-совместимый GPU и драйвер (NVIDIA / AMD / Intel)
- **PipeWire** (для захвата живого фона и миниатюр окон)
- Инструменты сборки: `cmake >= 3.20`, C++20 компилятор (`g++` / `clang++`), `pkg-config`, `wayland-scanner`, `glslc` (`shaderc`), `ninja` (опционально)

---

## Установка зависимостей

### Arch Linux / CachyOS / EndeavourOS
```bash
sudo pacman -S --needed base-devel cmake ninja pkgconf \
  wayland wayland-protocols libxkbcommon \
  vulkan-headers vulkan-icd-loader shaderc \
  cairo pango librsvg glib2 pipewire
```

### Fedora
```bash
sudo dnf install gcc-c++ cmake ninja-build pkgconf-pkg-config \
  wayland-devel wayland-protocols-devel libxkbcommon-devel \
  vulkan-headers vulkan-loader-devel glslc \
  cairo-devel pango-devel librsvg2-devel glib2-devel pipewire-devel
```

### Ubuntu / Debian (24.04+)
```bash
sudo apt install build-essential cmake ninja-build pkg-config \
  libwayland-dev wayland-protocols libxkbcommon-dev \
  libvulkan-dev glslc \
  libcairo2-dev libpango1.0-dev librsvg2-dev libglib2.0-dev libpipewire-0.3-dev
```

---

## Готовые бинарники (без сборки)

Скачай готовый архив из [GitHub Releases](https://github.com/240peekgg/liquid-bar/releases/latest) (x86_64, Arch / CachyOS, `glibc 2.44+` — для более старых дистрибутивов собери из исходников ниже):

```bash
curl -LO https://github.com/240peekgg/liquid-bar/releases/latest/download/liquid-bar-v1.1.1-linux-x86_64.tar.gz
tar -xzf liquid-bar-v1.1.1-linux-x86_64.tar.gz
cd liquid-bar-v1.1.1-linux-x86_64
./install-prebuilt.sh
```

---

## Быстрая установка из исходников (рекомендуется)

Скрипт соберёт `liquid-dock` и `liquid-notify`, прогонит юнит-тесты, установит бинарники в `~/.local/bin` и подключит автозапуск через `systemd --user` (без `sudo`):

```bash
git clone https://github.com/240peekgg/liquid-bar.git
cd liquid-bar
chmod +x scripts/*.sh
./scripts/install.sh
```

> Убедитесь, что `~/.local/bin` добавлен в ваш `PATH` (обычно уже настроен в современных дистрибутивах).

### Ручная сборка (если нужно собрать без установки сервисов)
```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure

# Запуск вручную:
./build/dock/liquid-dock &
./build/notify/liquid-notify &
```

---

## Настройка KDE Plasma

### 1. Скрыть или удалить стандартную нижнюю панель Plasma
```bash
./scripts/hide-plasma-panel.sh          # перевести панель Plasma в auto-hide
./scripts/hide-plasma-panel.sh --remove # удалить нижнюю панель Plasma
```

Для быстрого переключения между `liquid-dock` и стандартной панелью Plasma можно использовать `./scripts/toggle-dock.sh`.

### 2. Уведомления (`liquid-notify`)
`liquid-notify` регистрируется на D-Bus шине как `org.freedesktop.Notifications`.
Если штатный виджет уведомлений KDE Plasma перехватывает имя раньше:
- Удалите виджет **«Уведомления» (Notifications)** из системного трея / панели Plasma **или** отключите всплывающие окна в *Параметры системы -> Уведомления*.
- Перезапустите сервис:
  ```bash
  systemctl --user restart liquid-notify.service
  ```
- Проверка тестовым уведомлением:
  ```bash
  notify-send -i dialog-information "Liquid Bar" "Liquid Glass уведомления работают!"
  ```

---

## Управление и фишки

| Действие | Результат |
| --- | --- |
| **ЛКМ по иконке** | Запуск приложения / активация окна / сворачивание активного окна |
| **Зажать ЛКМ и потянуть влево/вправо** | Перетаскивание закреплённых и открытых иконок с пружинной раздвижкой соседей и сохранением в `config.ini` |
| **СКМ по иконке** | Открыть новое окно приложения |
| **ПКМ по иконке / доку** | Контекстное меню (Новое окно, Свернуть/Показать, Закрепить, Закрыть, Убить дерево процессов, Настройки дока) |
| **Наведение на иконку с 2+ окнами (550 мс)** | Liquid Glass превью-карточки всех окон с живыми миниатюрами и кнопкой `×` |
| **Колёсико мыши по иконке с 2+ окнами** | Быстрое переключение между окнами приложения |
| **Клавиша `Meta` в полноэкранном приложении** | Выдвинуть док поверх Fullscreen и разблокировать курсор мыши без сворачивания игры (`Meta` / `Esc` / клик мимо — вернуть обратно) |
| **Ручной вызов Fullscreen Peek (CLI / хоткей)** | `qdbus6 org.liquiddock.Dock /Dock org.liquiddock.Dock.ToggleFullscreenPeek` или `pkill -USR1 -x liquid-dock` |

---

## Управление сервисами и конфигом

- **Конфигурация:** `~/.config/liquid-dock/config.ini` (подхватывается автоматически без перезапуска, редактируется также через графическое окно *ПКМ -> Настройки дока…*).
- **Выбор монитора (Multi-Monitor):**
  - В `~/.config/liquid-dock/config.ini` (секция `[dock]`): `output_name = DP-2` (или индекс `0`, `1`; пустое значение = автоматический выбор основного монитора).
  - Или через CLI / переменные окружения: `liquid-dock --output DP-2` (`LIQUID_DOCK_OUTPUT=DP-2`), `liquid-notify --output DP-2` (`LIQUID_NOTIFY_OUTPUT=DP-2`).
- **Управление `systemd --user`:**
  ```bash
  systemctl --user status liquid-dock.service liquid-notify.service
  systemctl --user restart liquid-dock.service liquid-notify.service
  journalctl --user -u liquid-dock -u liquid-notify -f
  ```

---

## Удаление

```bash
./scripts/uninstall.sh
```
Скрипт остановит и удалит `systemd --user` юниты и бинарники из `~/.local/bin`, сохранив ваш конфиг в `~/.config/liquid-dock/config.ini`.

---

## Структура проекта

```text
liquid-bar/
├── CMakeLists.txt                   # Корневая сборка liquid_common + dock + notify + 4 юнит-теста
├── protocols/                       # Wayland / KDE XML-протоколы (генерируются один раз в common)
├── shaders/                         # Общие Vulkan GLSL -> SPIR-V шейдеры (blur, glass, snow, ui)
├── common/                          # Общая статическая библиотека libliquid_common
│   ├── CMakeLists.txt
│   ├── math/dock_anim.h             # Аналитические пружины Spring1D, объёмосохраняющая желейность
│   ├── ipc/glass_state.h            # Потокобезопасный C++20 seqlock (placement-new + memory fences)
│   ├── config/                      # Парсер и сохранение config.ini
│   ├── platform/                    # PipeWire backdrop (memfd + D-Bus RPC, без /tmp и journalctl), multi-monitor wl_output, .desktop-парсер, SHM
│   └── render/                      # Vulkan Liquid Glass рендерер (glass_renderer)
├── dock/
│   ├── CMakeLists.txt               # Линкует liquid_common без повторной компиляции
│   └── src/
│       ├── main.cpp                 # Точка входа (--settings, --output)
│       ├── core/                    # DockApp lifecycle, poll loop, чистая логика окон (dock_window_logic.h)
│       ├── wayland/                 # Wayland registry, multi-monitor wl_output, layer-shell, Plasma windows
│       ├── input/                   # Мышь, клавиатура, drag-to-reorder, контекстное меню, курсор
│       ├── render/                  # Layout/анимации (dock_layout.cpp) и декомпозированный Cairo/Vulkan рендер
│       └── ui/                      # Лаунчер приложений, окно настроек, живые превью окон
├── notify/
│   ├── CMakeLists.txt               # Линкует liquid_common без повторной компиляции
│   └── src/
│       ├── main.cpp                 # Точка входа (--output)
│       ├── core/                    # Типы, Wayland multi-monitor lifecycle, события мыши
│       ├── dbus/                    # D-Bus сервер org.freedesktop.Notifications
│       └── render/                  # Вёрстка карточек, анимации и Liquid Glass рендер
├── systemd/                         # User-юниты liquid-dock.service и liquid-notify.service
├── scripts/                         # install.sh, uninstall.sh, hide-plasma-panel.sh, toggle-dock.sh (с бэкапом Plasma и systemd)
└── tests/                           # test_animations, test_window_logic, test_glass_state, test_monitor_selection
```
