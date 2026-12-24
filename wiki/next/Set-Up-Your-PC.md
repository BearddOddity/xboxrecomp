# Set Up Your PC

> **Level:** Beginner · **Time:** 30 to 60 min, mostly downloads

**You install a few free tools, download xboxrecomp, and check that it all works.** You do this once per PC.

These steps are for Windows 10 and 11. On another system, go to [Linux](#linux) or [macOS](#macos).

## Step 1: Open a terminal

A terminal is a window where you type commands instead of clicking.

1. Open the Start menu and type `PowerShell`.
2. Open **Windows PowerShell**.

To run a command from this Wiki: copy it, right-click in the terminal to paste it, and press Enter. Run them one at a time, and wait until each one is done.

## Step 2: Install the tools

`winget` is the installer that comes with Windows. If Windows asks whether an app may make changes, choose **Yes**.

**Python** runs the xboxrecomp tools:

<!-- skip: the test PC already has it -->
```powershell
winget install -e --id Python.Python.3.12
```

**Git** downloads xboxrecomp, and later saves versions of your work:

<!-- skip: the test PC already has it -->
```powershell
winget install -e --id Git.Git
```

**CMake** gets your project ready to build:

<!-- skip: the test PC already has it -->
```powershell
winget install -e --id Kitware.CMake
```

**Visual Studio 2022** has the compiler, the program that turns C code into an `.exe`. This one is several gigabytes, so it takes a while:

<!-- skip: the test PC already has it -->
```powershell
winget install -e --id Microsoft.VisualStudio.2022.Community --override "--wait --passive --add Microsoft.VisualStudio.Workload.NativeDesktop --includeRecommended"
```

Now **close the terminal and open a new one**. A terminal only finds tools that were installed before you opened it.

**Capstone** lets Python read processor code:

```powershell
py -3 -m pip install capstone
```

<details>
<summary>Would you rather click through installers?</summary>

1. [Python 3.10 or newer](https://www.python.org/downloads/). On the first screen, tick **Add python.exe to PATH**.
2. [Git](https://git-scm.com/download/win). The default choices are fine.
3. [CMake](https://cmake.org/download/). Choose **Add CMake to the system PATH**.
4. [Visual Studio 2022 Community](https://visualstudio.microsoft.com/vs/community/). Tick **Desktop development with C++**.
5. Open a new terminal and run `py -3 -m pip install capstone`.

</details>

## Step 3: Download xboxrecomp

These commands make a folder called `C:\recomp` and download xboxrecomp into it:

```powershell
mkdir C:\recomp
cd C:\recomp
git clone -c advice.detachedHead=false --branch vNEXT https://github.com/sp00nznet/xboxrecomp.git
cd xboxrecomp
```

`--branch vNEXT` gets the release that these pages are written for. A short folder name like `C:\recomp` helps too: Windows has trouble with very long paths.

> [!TIP]
> You run most commands from the xboxrecomp folder. Whenever you open a new terminal, go back there first:
> ```powershell
> cd C:\recomp\xboxrecomp
> ```

## Step 4: Check your PC

One command looks at everything you need:

```powershell
py -3 -m tools.setup_check
```

It prints a line for each thing it checked. At the end, it should say:

```text
Result: ... 0 fail
```

| The line starts with | What it means |
|---|---|
| `[PASS]` | This is fine |
| `[WARN]` | You can go on without it. It's normal to see this for `pefile`, `pytest` and the build folder |
| `[FAIL]` | Something you need is missing. The `Fix:` line below it says what to do. Do that, then run the check again |

## Linux

1. Install Python 3.10 or newer and Git with your system's package manager.
2. Download xboxrecomp and install what it needs. The line with `install_deps.sh` asks for your password, because it installs packages:
   ```bash
   mkdir -p ~/recomp && cd ~/recomp
   git clone -c advice.detachedHead=false --branch vNEXT https://github.com/sp00nznet/xboxrecomp.git
   cd xboxrecomp
   bash tools/linux/install_deps.sh
   python3 -m venv .venv && source .venv/bin/activate && python3 -m pip install capstone
   ```
3. Check your PC with `python3 -m tools.setup_check`.

This works on Debian, Ubuntu, Arch, Fedora and the systems based on them.

## macOS

1. Install [Homebrew](https://brew.sh), then the tools:
   ```bash
   brew install python git cmake sdl2 libepoxy pkg-config openssl@3
   ```
2. Download xboxrecomp:
   ```bash
   mkdir -p ~/recomp && cd ~/recomp
   git clone -c advice.detachedHead=false --branch vNEXT https://github.com/sp00nznet/xboxrecomp.git
   cd xboxrecomp
   python3 -m venv .venv && source .venv/bin/activate && python3 -m pip install capstone
   ```
3. Check your Mac with `python3 -m tools.setup_check`.

Use a Mac with an Apple chip if you can. On an Intel Mac, sound and controllers don't work yet.

## Read the commands on Linux and macOS

The other pages show Windows commands. This is how to read them on your system:

| Where a page says | You type |
|---|---|
| `py -3` | `python3` |
| `C:\recomp\my-game` | `~/recomp/my-game` |
| `xcopy /E /I` and `copy` | `cp -r` and `cp` |
| `notepad` and a file | Any text editor, for example `nano` |
| `build\Release\my_game_recomp.exe` | `./build/my_game_recomp` |
| A script that ends in `.cmd` | The version that ends in `.sh`, which is on the same page |

Each time you open a new terminal, go to the xboxrecomp folder and run `source .venv/bin/activate` first. It gives you the Python that has what the tools need.

Fewer games have been tried on Linux and macOS than on Windows. If something is different there, tell people on [Discord](https://discord.gg/CRpzGWZFcu).

## If something goes wrong

| You see | Do this |
|---|---|
| A tool "is not recognized", right after you installed it | Close the terminal and open a new one |
| `py` is still not recognized | Type `python` wherever this Wiki says `py -3` |
| `cmake` is still not recognized | Install it again by hand, and choose **Add CMake to the system PATH** |
| `winget` is not recognized | Install **App Installer** from the Microsoft Store, or use the installers above |
| `[FAIL] Python package: capstone` | Run `py -3 -m pip install capstone` again |
| Something else | [[Fix a Problem]], or [[Ask for Help]] |

**Next:** [[Practice Without a Game]]
