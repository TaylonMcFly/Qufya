# Windows setup and build

## Run the prebuilt application

1. Download the latest `Qufya-0.1.0-windows-x64.zip` from [GitHub Releases](https://github.com/TaylonMcFly/Qufya/releases/latest).
2. Extract the entire archive to a folder you can write to. Keep `Qufya.exe`, the Qt DLLs, and the `platforms` folder together.
3. Copy `config.desktop.example.toml` to `config.toml` in the extracted folder. The first launch creates the portable `settings.ini` from this legacy TOML profile and keeps a backup. The example contains placeholder IPC endpoints.
4. Start `Qufya.exe`. Add your own model or provider in **Settings → Models**; the package includes no model weights or credentials.

The archive includes Microsoft's Visual C++ redistributable installer. Run `vc_redist.x64.exe` if Windows reports a missing Visual C++ runtime, then restart Qufya.

The desktop app can be used for model chat without the Python orchestrator. Project tasks that use tools need a separately running orchestrator and a working IPC configuration. The packaged Qt app does not start that service by itself. The repository contains the orchestrator source; its Python modules use the Python standard library (Python 3.11 or newer). Set real local IPC endpoints in the profile before connecting. Before the first app launch, edit `config.toml`; afterward, close Qufya and edit the active `settings.ini`. From the repository checkout, start the service and point it at the profile beside the installed app:

```powershell
$appDir = 'C:\path\to\extracted\Qufya'
py -3.11 -B -m orchestrator.main --config "$appDir\config.toml"
```

Then use **Reconnect** in Qufya. The example IPC endpoints are placeholders. Optional Git MCP support has separate dependencies listed in `ui/requirements-git-mcp.txt`.

## Build from source

Requirements:

- Windows 10/11 x64.
- Visual Studio 2022 with the **Desktop development with C++** workload and Windows SDK.
- CMake 3.24 or newer and Ninja.
- Qt 6.8.3 for MSVC 2022 x64, with Core, Gui, Widgets, Network, and Svg. Multimedia is optional.

From a PowerShell prompt where the Visual Studio C++ tools are available, set `Qt6_DIR` to the Qt SDK's `lib\cmake\Qt6` folder, then configure and build:

```powershell
$env:Qt6_DIR = 'C:\Qt\6.8.3\msvc2022_64\lib\cmake\Qt6'
cmake --preset win64-msvc
cmake --build --preset win64-msvc
ctest --preset win64-msvc
```

Use the actual install path if Qt is elsewhere. The CMake target deploys the Qt runtime beside `aidu-ui.exe` when `windeployqt` is available. The prebuilt release is packaged from the repository's own GitHub source revision, not copied from another local installation.

Linux support is in progress; **Linux tests are coming soon.**
