# OpenZinc for KCC

Windows, menus, buttons, lists and text fields for programs compiled with kcc,
on ARM64 and Intel (x86-64): in the terminal, or as graphical windows with
Motif and X11. On macOS the libraries contain both CPUs.

Based on [OpenZinc](https://sourceforge.net/projects/open-zinc/) (`OZ1.zip`,
2016), the open-source release of Zinc Application Framework 4.2.

## Using it

Zinc's own source code is not in this repository. With `BUILD_OPENZINC` on, CMake
downloads the original archive (88 MB), takes out the files it needs, applies
[`openzinc.patch`](openzinc.patch) and builds the library in your own folder,
`~/.kcc/openzinc`:

```bash
cmake -DBUILD_OPENZINC=ON ..
make
```

| In `~/.kcc/openzinc` | What it holds                                     |
| -------------------- | ------------------------------------------------- |
| `include`, `lib`     | What programs are compiled and linked with        |
| `zinc-4.2`           | Zinc's changed source                             |
| `motif`              | Motif, for the graphical version                  |
| `downloads`          | The archives; delete them to save space, and they are downloaded again when needed |

Set `OPENZINC_DIR` to use another folder, and `OPENZINC_ARCHIVE` to use a copy of
`OZ1.zip` you already have. `unzip` and `patch` are needed; macOS has both.

From the build folder:

```bash
./bin/kcc -I ~/.kcc/openzinc/include -L ~/.kcc/openzinc/lib -lopenzinc -lncurses -lc++ -o demo ../examples/openzinc_demo.c
./demo
```

Add `-arch x86_64` or `-arch arm64` to choose the CPU. On Linux, use `-lstdc++`
instead of `-lc++`.

Zinc is written in C++, which kcc cannot compile, so C programs use the
functions in [`include/openzinc.h`](include/openzinc.h). C++ programs, compiled
with another compiler, can use all of Zinc's classes through `ui_win.hpp`:
compile them with `-std=gnu++98 -DZIL_CURSES -DZIL_KCC`.

### Graphical windows

The same program can show graphical windows instead: only the libraries it is
linked with change. On macOS this needs [XQuartz](https://www.xquartz.org).
Turn it on when configuring KCC, which then also downloads Motif 2.3.8 (5.7 MB)
and builds it for both CPUs; that takes about a minute:

```bash
cmake -DBUILD_OPENZINC_MOTIF=ON ..
make
./bin/kcc -I ~/.kcc/openzinc/include -L ~/.kcc/openzinc/lib -L /opt/X11/lib -lopenzinc-motif -lXm -lXmu -lXt -lXext -lX11 -liconv -lc++ -o demo ../examples/openzinc_demo.c
./demo
```

Set `OPENZINC_MOTIF_ARCHIVE` to use a copy of `motif-2.3.8.tar.gz` you already
have. On Linux, install Motif's development files first, and use `-lstdc++`
instead of `-liconv -lc++`.

Fonts can be changed with the X resources `zincSmallFont`, `zincDialogFont` and
`zincSystemFont`. C++ programs leave out `-DZIL_CURSES` and add the include
folders of Motif (`~/.kcc/openzinc/motif/arm64/include`) and X11.

### Keys in the terminal version

| Key                | Action                 |
| ------------------ | ---------------------- |
| Tab, arrows        | Move between controls  |
| Enter, Space       | Select                 |
| F10                | Open the menu          |
| Ctrl+N             | Next window            |
| Ctrl+D             | Close the window       |

## Limits

- The terminal version is black and white and doesn't use the mouse.
- The graphical version runs in XQuartz, with Motif's 1990s look: Zinc has no
  version for the current macOS interface. Programs need XQuartz to run.
- The Linux build has not been tested.

## What is changed

`zinc_files.txt` lists the files taken from the archive: OpenZinc's Curses
(`d_*.cpp`) and Motif (`m_*.cpp`) versions and what they share. They get
lower-case names and Unix line endings. `openzinc.patch` changes these, which
then say so in their first line:

- `ui_env.hpp`: settings for 64-bit macOS and Linux (`ZIL_KCC`).
- `ui_gen.hpp`, `d_print.cpp`, `d_title.cpp`, `d_win.cpp`: standard C++ rules
  for default arguments and for variables declared in `for` loops.
- `z_stdarg.cpp`: not used; it reorders arguments in a way 64-bit CPUs don't allow.
- `z_event.cpp`: rests while waiting for a key instead of using a whole CPU
  core; with Motif, checking for events without waiting no longer waits.
- `z_app.cpp`: `main()` moved to `z_main.cpp`, so that programs can have their
  own, and the library can be started again after it was closed.
- `m_dsp.cpp`: uses Zinc's own font settings, as Motif 2.3 has no default font,
  and keeps one X11 connection when the library is started again.
- `m_sys.cpp`, `m_win2.cpp`, `m_hlist.cpp`: variables used before they had a
  value; `m_win2.cpp` also copied overlapping text with `memcpy`.
- `m_vlist.cpp`, `m_hlist.cpp`, `m_button.cpp`, `m_intl.cpp`: OpenZinc's changes
  for Linux, also used on macOS.
- `m_error1.cpp`: 64-bit pointers.
- `i_curses.cpp`: accepts the code today's Backspace keys send.

The files in `src/` and `include/`, and the scripts, were written for KCC.

## License

GNU Lesser General Public License, version 3 or later: see
`COPYING.LESSOR.txt` and `COPYING.txt`. A few of Zinc's files only have its
older copyright line. `z_printf.cpp` and `z_scanf.cpp` also
contain code from the University of California, under the notice in those files.

Motif is not part of this SDK: the build downloads it. It is under the GNU
Lesser General Public License, version 2.1 or later. Programs linked with
`libXm.a` contain it, so distributing them has to follow that license too.
