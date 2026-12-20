<div align="center">

# Liquid Bar

Док и уведомления для KDE Plasma 6 на Wayland

![Liquid Bar — Vulkan Liquid Glass Dock](assets/dock.png)

<br>

![Liquid Bar — Vulkan Liquid Glass Notifications](assets/notify.png)

</div>

---

Liquid Bar состоит из двух приложений на C++20. Док и уведомления получают фон через PipeWire, рисуют текст и значки через Cairo и обрабатывают стекло в Vulkan.

## Управление

- Левый клик сворачивает активное окно или возвращает приложение на передний план. После `Meta+D` док остаётся видимым даже с автоскрытием.
- Удерживайте значок и потяните его вдоль дока, чтобы изменить порядок внутри группы. Порядок закреплённых приложений сохраняется.
- Если у приложения несколько окон, задержите курсор над значком для просмотра миниатюр или прокрутите колесо для переключения. Средняя кнопка на миниатюре закрывает выбранное окно.

## Производительность и сон

- Анимацию задаёт композитор. В настройках «Частота фона» можно отдельно ограничить обновление фона до 10–360 кадров/с. «Авто» использует частоту монитора.
- При вызове дока через `Meta` стекло показывает полноэкранную игру. После полного скрытия дока и закрытия всплывающих окон захват приложений прекращается.
- После сна или потери поверхности Wayland док запрашивает перезапуск. Автоматическое восстановление обеспечивает пользовательская служба systemd, которую включает установщик. Если вы запускаете бинарник вручную, после выхода процесса его нужно запустить повторно.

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
   - **Встроенный лаунчер приложений с поиском** (кнопки питания: Сон / Перезагрузка / Завершение работы, закрепление ПКМ).
   - **Подсветка при наведении** включена по умолчанию. Яркие участки значка мягко рассеивают свет с сохранением цвета. Переключатель находится в *Настройки дока → Док* (`hover_bloom` в разделе `[dock]`). После остановки анимации эффект не запрашивает новые кадры.
   - **Встроенное окно настроек** (ПКМ по доку -> *Настройки дока…*) с live-применением и hot-reload конфига `~/.config/liquid-dock/config.ini`.

2. **`liquid-notify`** (`notify/`) — Wayland Liquid Glass демон уведомлений:
   - Поддержка D-Bus интерфейса `org.freedesktop.Notifications` (перехватывает уведомления от Telegram, Discord, браузеров, системы и т.д.).
   - Реалтайм Vulkan Liquid Glass карточки в правом нижнем углу (до 4 карточек одновременно) с иконками приложений, кликабельными action-кнопками и наследованием оптических настроек стекла из `~/.config/liquid-dock/config.ini`.

> Отдельные часы на рабочий стол (`liquid-clock`) вынесены в отдельный репозиторий — `liquid-dock` и `liquid-notify` полностью независимы, но сохраняют совместимость с ними через shared memory и ignore-список окон.

---

## Меню приложений

Док читает каталог и выполняет поиск в фоновом потоке. Сначала он готовит первые 16 строк, затем остальной список. Значки подгружаются по мере прокрутки, с запасом на четыре строки.

1. Вверху идут приложения с пометкой **«Новое»**. Она появляется у новых ярлыков после первого сканирования и снимается после успешного запуска или перехода в окно приложения.
2. Следом идут недавно использованные приложения. Последнее открытое стоит первым в этой группе.
3. Остальные упорядочены по дате создания ярлыка, если она доступна. При совпадении дат учитывается название.

При поиске точное совпадение и начало названия имеют приоритет. Для одинаково подходящих результатов сохраняется порядок меню.

При первом запуске док запоминает уже установленные приложения и по возможности читает из истории KDE их идентификаторы и время запуска. Дальше он хранит историю локально в `$XDG_STATE_HOME/liquid-dock/launcher-history` (обычно `~/.local/state/liquid-dock/launcher-history`). Обновление пакета с прежним идентификатором ярлыка сохраняет его место в истории.

---

## Требования

- **KDE Plasma 6** на **Wayland** (`kwin_wayland` с поддержкой `zwlr_layer_shell_v1`, `org_kde_plasma_window_management`, `zkde_screencast_unstable_v1`)
- **Vulkan**-совместимый GPU и драйвер (NVIDIA / AMD / Intel)
- **SQLite 3** (для чтения истории приложений KDE)
- **PipeWire** (для захвата живого фона и миниатюр окон)
- Инструменты сборки: `cmake >= 3.20`, C++20 компилятор (`g++` / `clang++`), `pkg-config`, `wayland-scanner`, `glslc` (`shaderc`), `ninja` (опционально)

---

## Установка зависимостей

### Arch Linux / CachyOS / EndeavourOS
```bash
sudo pacman -S --needed base-devel cmake ninja pkgconf \
  wayland wayland-protocols libxkbcommon \
  vulkan-headers vulkan-icd-loader shaderc \
  cairo pango librsvg glib2 pipewire sqlite
```

### Fedora
```bash
sudo dnf install gcc-c++ cmake ninja-build pkgconf-pkg-config \
  wayland-devel wayland-protocols-devel libxkbcommon-devel \
  vulkan-headers vulkan-loader-devel glslc \
  cairo-devel pango-devel librsvg2-devel glib2-devel pipewire-devel sqlite-devel
```

### Ubuntu / Debian (24.04+)
```bash
sudo apt install build-essential cmake ninja-build pkg-config \
  libwayland-dev wayland-protocols libxkbcommon-dev \
  libvulkan-dev glslc \
  libcairo2-dev libpango1.0-dev librsvg2-dev libglib2.0-dev libpipewire-0.3-dev libsqlite3-dev
```

---

## Что меняется при установке

Запускайте установщик **из сеанса Plasma 6 без sudo**. Для замены панели нужны Python 3, `busctl` и пользовательский `systemd`.

По умолчанию обе версии установщика заменяют нижнюю панель с диспетчером задач KDE на Liquid Bar. Вместе с ней исчезают её системный лоток, часы и другие виджеты. При наведении на край экрана и после перезагрузки эта панель больше не появляется. Остальные панели и рабочий стол Plasma сохраняются.

Перед заменой скрипт сохраняет раскладку, настройки Plasma, пользовательские файлы служб и автозапуска, а также состояние служб в `~/.config/liquid-dock-backup/`. Панель удаляется после запуска дока и проверки его процесса через D-Bus. При ошибке запуска она остаётся на месте.

Чтобы оставить панель KDE, добавьте `--keep-plasma` к команде установки. Запуск отдельного бинарника не меняет панели.

## Готовые бинарники (без сборки)

Скачай готовый архив из [GitHub Releases](https://github.com/240peekgg/liquid-bar/releases/latest) (x86_64, Arch / CachyOS, `glibc 2.44+` — для более старых дистрибутивов собери из исходников ниже):

```bash
version=v1.1.8
name="liquid-bar-$version-linux-x86_64"
url="https://github.com/240peekgg/liquid-bar/releases/download/$version"
curl -fLO "$url/$name.tar.gz"
curl -fLO "$url/SHA256SUMS.txt"
sha256sum --check --ignore-missing SHA256SUMS.txt
tar -xzf "$name.tar.gz"
cd "$name"
./scripts/install.sh --prebuilt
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

### 1. Переключение между Liquid Bar и панелью Plasma

Если установлена предыдущая версия, запустите установщик из нового архива с флагом `--prebuilt`. Если уже запущена служба Liquid Dock, заменить нижнюю панель можно отдельно.

```bash
./scripts/hide-plasma-panel.sh --remove
```

Команда `./scripts/toggle-dock.sh` переключает док и сохранённую панель. Для восстановления одной панели без остановки дока есть `./scripts/hide-plasma-panel.sh --restore`. Восстановление использует раскладку из резервной копии и сохраняет текущие настройки рабочего стола.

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
Если установщик заменил панель KDE, скрипт сначала восстановит её. Затем он остановит и удалит `systemd --user` юниты и бинарники из `~/.local/bin`, сохранив ваш конфиг в `~/.config/liquid-dock/config.ini`.

---

## Структура проекта

```text
liquid-bar/
├── CMakeLists.txt                   # Корневая сборка liquid_common + dock + notify + тесты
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
└── tests/                           # test_animations, test_window_logic, test_glass_state, test_monitor_selection, test_plasma_panel, test_launcher_index, test_icon_art
```
