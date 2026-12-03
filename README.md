# TCC
Time Complexity Calculator

# Usage

TCC parses a C++ source file with Clang and analyzes the functions defined in
it. It does not compile or run your code.

```powershell
.\build\release\tcc.exe path\to\file.cpp --
```

The trailing `--` tells the tool there is no `compile_commands.json` for the
input file, so default compiler flags are used. To analyze a file that needs
extra include paths or defines, put those flags after the `--`:

```powershell
.\build\release\tcc.exe path\to\file.cpp -- -Iinclude -DDEBUG -std=c++17
```

If your project has a `compile_commands.json`, pass the folder containing it
with `-p` instead of using `--`, and TCC will use the exact flags from your
build:

```powershell
.\build\release\tcc.exe -p path\to\build path\to\file.cpp
```

You can pass several source files in one run. Each is parsed and analyzed
separately. Run `tcc.exe --help` to list all options.

Use small, self-contained files while testing. Files that include third-party
headers will produce errors unless you give their include paths after the `--`.

## Example

Running TCC on [`tests/inputs/O-n^2.cpp`](tests/inputs/O-n%5E2.cpp), a bubble sort:

```powershell
.\build\release\tcc.exe "tests\inputs\O-n^2.cpp" --
```

```text
### Time Complexity Calculator ###
C:\dev\TCC\tests\inputs\O-n^2.cpp
- main: O(n^2)
- quadraticTime: O(n^2)

Files Analyzed: 1
Functions Analyzed: 2
```
