# Set Up Your PC

> **Level:** Beginner · **Time:** 30 to 60 min, mostly downloads

**You install a few free tools, download xboxrecomp, and check that it all works.** You do this once per PC.

These steps are for Windows 10 and 11. On another system, see [Linux and macOS](#linux-and-macos).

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
git clone -c advice.detachedHead=false --branch v0.19.0 https://github.com/sp00nznet/xboxrecomp.git
cd xboxrecomp
```

`--branch v0.19.0` gets the release that these pages are written for. A short folder name like `C:\recomp` helps too: Windows has trouble with very long paths.

> [!TIP]
> You run most commands from the xboxrecomp folder. Whenever you open a new terminal, go back there first:
> ```powershell
> cd C:\recomp\xboxrecomp
> ```

## Step 4: Check that it works

Run these four commands:

```powershell
py -3 --version
git --version
cmake --version
py -3 -c "import capstone; print('capstone', capstone.__version__)"
```

Each one should answer with a version number, like this. Newer numbers are fine.

<!-- skip: versions differ -->
```text
Python 3.12.10
git version 2.51.0.windows.1
cmake version 4.1.1
capstone 5.0.7
```

The compiler gets its check on the next page, where you build your first program.

## If something goes wrong

| You see | Do this |
|---|---|
| A tool "is not recognized", right after you installed it | Close the terminal and open a new one |
| `py` is still not recognized | Type `python` wherever this Wiki says `py -3` |
| `cmake` is still not recognized | Install it again by hand, and choose **Add CMake to the system PATH** |
| `winget` is not recognized | Install **App Installer** from the Microsoft Store, or use the installers above |
| `No module named capstone` | Run `py -3 -m pip install capstone` again |
| Something else | [[Fix a Problem]], or [[Ask for Help]] |

## Linux and macOS

The xboxrecomp tools run on Linux and macOS too, so you can turn a game into C there. The next part is different: in v0.19.0, the starter project that you build your game with is for Windows only.

**The easiest way around that is [[Build With xbr]].** It is a separate tool that builds the Windows version of your game on Linux or macOS.

To run the xboxrecomp tools themselves:

- **Linux** (Python 3.10 or newer and Git from your package manager):
  ```bash
  git clone --branch v0.19.0 https://github.com/sp00nznet/xboxrecomp.git
  cd xboxrecomp
  python3 -m venv .venv
  source .venv/bin/activate
  python3 -m pip install capstone
  ```
- **macOS**: clone it the same way, then run `bash tools/macos/setup.sh` in the xboxrecomp folder.

Where this Wiki says `py -3`, type `python3`. Where a path has `\`, type `/`.

**Next:** [[Practice Without a Game]]
