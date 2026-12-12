# Qufya

**A native desktop workspace for AI models and development workflows.**

> **Integration baseline:** This repository is a starting point prepared for merging with an existing system. It is not yet the fully integrated product. Review the runtime and connect the required services in the target system before treating the combined system as complete.

> **Базовый вариант для интеграции:** этот репозиторий подготовлен как основа для объединения с уже существующей системой. Это ещё не полностью интегрированный продукт. Перед использованием объединённой системы проверьте её runtime и подключите необходимые службы.

## What is included

- Qt 6 desktop interface written in C++.
- Native C++ core, command-line client, and broker components.
- Model and provider settings, project workspace, Git diff view, and terminal UI.
- Python orchestrator source and IPC components.
- CMake build presets and focused C++ and Python checks.

## Integration status

The Python orchestrator is included as source code. A Qt-only launch does not start that service automatically. Tool-enabled project execution requires a separate orchestrator process and a working IPC connection. The example desktop profile contains placeholder IPC endpoints for local setup.

## Build requirements

- CMake 3.24 or newer.
- A C++23 compiler and Ninja.
- Qt 6.5 or newer with Widgets, Core, Gui, Network, and Svg. Qt Multimedia is optional.
- Python dependencies are needed only for the Python components. The optional Git MCP package is listed in `ui/requirements-git-mcp.txt`.

The included presets target Windows with MSVC and Linux with GCC. Make sure `Qt6_DIR` or `CMAKE_PREFIX_PATH` points to your Qt SDK. From the repository root, configure and build with:

```powershell
cmake --preset win64-msvc
cmake --build --preset win64-msvc
ctest --preset win64-msvc
```

For a native CLI and broker build without the Qt interface, use `cmake -S . -B build/no-ui -DAIDU_BUILD_UI=OFF` followed by `cmake --build build/no-ui`.

## Local configuration

Start from `config.desktop.example.toml` and create a private `config.toml` for your machine. Keep API credentials, model paths, runtime state, and personal settings out of version control. The example uses placeholder IPC endpoints and does not provide a running orchestrator.

## Repository structure

| Path | Purpose |
| --- | --- |
| `ui/` | Qt desktop interface and model integrations |
| `core/` | Native IPC, configuration, cryptography, and platform services |
| `orchestrator/` | Python orchestration and project coding components |
| `broker/` | Scoped native broker and execution components |
| `cli/` | Native command-line entry point |
| `tests/` | C++ probes and Python smoke checks |

## Русский

Qufya — настольная среда на Qt для работы с AI-моделями и проектами. Репозиторий содержит базовый вариант для объединения с существующей системой. Оркестратор на Python находится в исходниках, однако Qt-only запуск сам его не поднимает. Для выполнения задач с инструментами нужны отдельный процесс оркестратора и рабочее IPC-соединение.

Сборка использует CMake, C++23, Ninja и Qt 6. Для Windows подготовлен preset `win64-msvc`. Локальные конфигурации, ключи, пути к моделям и состояние приложения храните вне Git.
