# KCC - The Kayte C Compiler

KCC is a simple, modular C and Objective-C compiler built from the ground up in C.
It is designed as an educational tool for exploring the entire compilation pipeline,
from preprocessing and lexical analysis to parsing, Abstract Syntax Tree (AST) generation,
and native assembly code generation.

The compiler is cross-platform, generating native assembly for **Apple Silicon (ARM64)**
and **Intel/AMD (x86-64)** hosts, and cross-compiling for retro console targets:
the **Sega Saturn** (SH-2) and **Sega Dreamcast** (SH-4).

---

## Features & Current Status

KCC is under active development.
The core C compiler is functional, with a growing set of advanced features,
retro console targets, and experimental support for Objective-C.

### ✅ Core Compiler Features

- **Cross-Platform Code Generation**: Generates assembly for ARM64 and x86-64 host architectures.
- **Complete Frontend**: Features a robust preprocessor, lexer, and a recursive descent parser.
- **Abstract Syntax Tree (AST)**: Builds a comprehensive AST to represent the source code's structure.
- **Symbol Table**: Manages variable scoping, function signatures, and complex type tracking.
- **Control Flow**: Full support for `if`/`else`, `while`, `for`, and `switch` statements.
- **Expressions**: Correctly handles arithmetic, comparison, logical, and unary operators according to standard precedence.
- **Variables & Functions**: Full support for declarations, assignments, parameter passing, and function calls.
- **Storage Classes & Qualifiers**: `static`, `extern`, `const`, and `volatile`.

### 🎮 Retro Console Targets

- **Sega Saturn (SH-2)**: `kcc -arch sh2 -S` generates SH-2 assembly from C: integers (64-bit ones too), pointers, structs, function calls and inline assembly. Floating point is not supported yet and is reported as an error. kcc builds the Saturn SDK (`saturn_sdk/`) and links programs with it (see below). It also makes disc images. The programs have only run on the model of a Saturn in `tests/saturn`, not on a real one.
- **Sega Dreamcast (SH-4)**: Dedicated `main_dreamcast.c` entry point, SH-4 code generator, instruction set, optimizer, and register allocator (`src/sh4_*`), plus Dreamcast runtime/hardware support (AICA, GD-ROM, Maple, PowerVR, VMU) in `include/`. Ships a Dreamcast SDK (`dreamcast_sdk/`).
- **Cross-compiler toolchains**: CMake can build GCC-based `sh-elf` cross-toolchains for SH-2 and SH-4 from source (see `toolchain/gcc-sh2/`, `toolchain/gcc-sh4/`, and `sh2_build.sh`).

### 🆕 Advanced Type System

- **Complete Numeric Types**: Full support for all C numeric types (`int`, `long`, `float`, `double`, `char`, `short`, and their `unsigned` variants) and literal suffixes (`123L`, `456UL`, `3.14f`).
- **Function Pointers**: First-class support for declaring, assigning, and invoking function pointers, including arrays of function pointers.
- **Type Operations**: Implements explicit type casting (e.g., `(int)3.14f`) and a `sizeof` operator that works on both types and variables.
- **Enhanced String Handling**: Treats string literals as character arrays with proper null terminator handling.

### 🆕 Array & Pointer Support

- **Static Arrays**: Full support for single and multi-dimensional arrays, including literal initializers (`int arr[] = {1, 2, 3}`).
- **Dynamic Arrays**: Integrates with `malloc`/`free` and includes optional runtime bounds checking.
- **Pointer Arithmetic**: Complete support for the address-of (`&`) and dereference (`*`) operators, along with pointer arithmetic.

### 🆕 Complex Data Types

- **Structures**: `struct` declarations with nested members and member access via dot notation.
- **Unions**: `union` support for shared memory type definitions.
- **Enums**: `enum` support for creating type-safe named constants.
- **Typedef**: `typedef` for creating custom type aliases to improve code readability.

### 🚧 Objective-C Support (Experimental)

- **Lexical Analysis**: (Complete) Recognizes Objective-C keywords (`@interface`, `id`, `self`), literals (`@"string"`), and directives.
- **Parser Integration**: (In Progress) Can parse basic interface/implementation blocks and method declarations.
- **Code Generation**: (Experimental) ⚠️ Code generation is limited and requires linking against an Objective-C runtime. Full compilation of Objective-C code is not yet supported.

🆕 Objective-C Lexical Analysis: Enhanced lexer with support for:

- `@` tokens and directives (`@interface`, `@implementation`, `@protocol`, etc.)
- Objective-C literals (`@"string"`, `@123`, `@[...]`, `@{...}`)
- Property attributes (`atomic`, `nonatomic`, `retain`, `assign`, etc.)
- Objective-C keywords (`id`, `self`, `super`, `nil`, `YES`, `NO`)
- Foundation types (`NSString`, `NSArray`, `NSDictionary`)

---

## Quick Start

### Prerequisites

- A C compiler (e.g., Clang, GCC)
- CMake (version 3.16 or later)

### Build Instructions

```bash
# Clone the repository
git clone https://www.github.com/ringsce/kcc.git
cd kcc

# Create a build directory
mkdir build && cd build

# Configure with CMake (host build: ARM64/x86-64)
cmake .. -DCMAKE_BUILD_TYPE=Release -DBUILD_GCC_SH2=OFF

# Compile the project
make

# Run tests (optional)
make test_all
```

The compiler is written to `build/bin/kcc`. On macOS, add
`"-DCMAKE_OSX_ARCHITECTURES=arm64;x86_64"` to build one kcc that runs on both
Apple Silicon and Intel Macs.

### Choosing the CPU: ARM64 or Intel

Any kcc build can generate code for either CPU. The default is the machine kcc runs on.

```bash
./bin/kcc -arch arm64  -o hello-arm ../examples/teste.c
./bin/kcc -arch x86_64 -o hello-intel ../examples/teste.c

# Assembly only, also for the other operating system
./bin/kcc --target=x86_64-linux -S -o demo ../examples/multiarch_demo.c

# ELF assembly for a program that runs without an operating system
./bin/kcc -arch arm64 --bare-metal -S -o demo ../examples/multiarch_demo.c
```

`tests/run_programs.sh bin/kcc` compiles and runs the programs in `tests/programs`
for each CPU and compares the results with the system compiler's.

### What the ARM64/x86-64 compiler accepts

- `char`, `short`, `int`, `long` (and `long long`), each also `signed` or `unsigned`, `float`, `double`, `void`, pointers, arrays (also of arrays, and pointers to them), `const`
- `enum`, with constants usable in array sizes and initializers
- `struct` and `union`: nested and anonymous ones, pointers to them, `.` and `->`, assignment, passing and returning them by value, `{...}` initializers with `.member =` and `[index] =`, and `(type){...}`
- `__attribute__` with `packed`, `aligned(N)`, `section` and `weak`; ones that only advise the compiler, such as `format`, are ignored
- Pointers to functions: in variables, tables, members, parameters and return types, with and without a `typedef`
- `#pragma pack`; other pragmas are ignored
- `static`, `extern` and `inline` functions; `static` variables inside functions; `extern` and repeated declarations of global variables
- Functions, prototypes, recursion, calls to the C library including `printf` and the common ones of `<math.h>`; functions of your own that take `...`, with `va_list`
- `_Static_assert`, `offsetof`, and the built-ins for swapping bytes, counting zero bits (`ctz`, `clz`) and atomic loads, stores, exchanges, additions and subtractions
- `if`, `while`, `do`, `for`, `switch` (also with `case 1 ... 5`), `break`, `continue`, `goto`, `return`; all operators
- `typedef`; `size_t`, `uint8_t` and the other fixed-size types are always known
- Casts, `sizeof`, constant expressions as array sizes, global variables, string and character literals
- Inline assembly: `asm("..." : outputs : inputs : changes)` with the constraints `r`, `m`, `i`, digits and the x86-64 register letters, named operands, and `register` variables tied to a register
- `#define`, with and without parameters (`#`, `##` and `...` too), `#if`/`#ifdef`/`#elif`/`#else`, `#include "file"`; system headers are skipped

Not yet supported, and reported as errors: bit-fields, `long double`, and Objective-C.

### Windows with OpenZinc

With `-DBUILD_OPENZINC=ON` the build also downloads OpenZinc and builds it in `~/.kcc/openzinc`: a library for windows, menus, buttons and text fields in the terminal, for both CPUs. With `-DBUILD_OPENZINC_MOTIF=ON` it also makes a graphical version for X11 (XQuartz on macOS). See [`openzinc_sdk/README.md`](openzinc_sdk/README.md).

```bash
./bin/kcc -I ~/.kcc/openzinc/include -L ~/.kcc/openzinc/lib -lopenzinc -lncurses -lc++ -o demo ../examples/openzinc_demo.c
./demo
```

### Generating code for the SH-2

The normal `kcc` also generates code for the Sega Saturn's CPU, as assembly for `sh-elf-as`:

```bash
./bin/kcc -arch sh2 -S -o demo demo.c      # writes demo.s
sh-elf-as --isa=sh2 -big -o demo.o demo.s
```

`tests/run_sh2.sh bin/kcc [folder with the sh-elf tools]` compiles the programs in
`tests/sh2` and runs them in QEMU. Without `sh-elf-as`, `sh-elf-ld`, `sh-elf-objcopy`
and `qemu-system-sh4eb` it only compiles them.

#### The Saturn SDK

`saturn_sdk/` has the startup code, a linker script and functions for the video,
sound, control pads, DMA, interrupts and CD of the Saturn; the headers are
`include/saturn*.h`. This builds it with kcc, together with a program:

```bash
saturn_sdk/build.sh -t <folder with the sh-elf tools> bin/kcc out game game.c
```

`out/game.bin` is what the Saturn loads to 0x06004000, and `out/game.elf` has the
same with symbols. `-t` can be left out when the tools are in `PATH`. With CMake,
the target `saturn_sdk` builds the library alone.

With `-i` it also makes a disc image, `out/game.iso` and `out/game.cue`. `-n` gives
the disc a title and `-f` a folder with files for it, whose names must be like
`FILENAME.EXT`. `saturn_sdk/demo` is a sample that shows a text from its disc and
moves a square with the control pad; `make saturn_demo` builds it, or:

```bash
saturn_sdk/build.sh -t <folder with the sh-elf tools> -n "KCC demo" -f saturn_sdk/demo/disc bin/kcc out demo saturn_sdk/demo/demo.c
```

The boot ROM of a Saturn only starts discs that have Sega's security code at their
start. That is Sega's work and not part of kcc, so without it the image is only for
emulators that run without a boot ROM. `-s` takes it from a file that you have:
`IP.BIN`, or the image of a Saturn disc. A console also needs a way to accept
copied discs.

`tests/run_saturn.sh bin/kcc [folder with the sh-elf tools]` runs a program that
uses all of the SDK on a small model of a Saturn.

### Building for Sega Saturn or Dreamcast

Saturn (SH-2) and Dreamcast (SH-4) support are separate CMake targets, each with an
optional cross-toolchain build. For the Saturn that is the normal `kcc` together with
the SDK, which needs the `sh-elf` tools (`-DSH_ELF_PATH=<folder>` if not in `PATH`). From the `build` directory:

```bash
# Configure for Sega Saturn (SH-2)
cmake .. -DKCC_TARGET_SATURN=ON

# Configure for Sega Dreamcast (SH-4)
cmake .. -DKCC_TARGET_DREAMCAST=ON

make
```

Useful CMake options (see `CMakeLists.txt` for the full list):

| Option                  | Default | Description                                     |
|--------------------------|---------|--------------------------------------------------|
| `KCC_TARGET_SATURN`      | `OFF`   | Build KCC targeting the Sega Saturn (SH-2)        |
| `KCC_SATURN_DUAL_CPU`    | `OFF`   | Enable dual SH-2 CPU support                      |
| `KCC_TARGET_DREAMCAST`   | `OFF`   | Build KCC targeting the Sega Dreamcast (SH-4)     |
| `KCC_DREAMCAST_VMU`      | `ON`    | Enable VMU (Visual Memory Unit) support           |
| `BUILD_SATURN_TOOLS`     | `ON`    | Build Saturn SDK tools (e.g. IPMaker)             |
| `BUILD_OPENZINC`         | `OFF`   | Download and build the OpenZinc SDK library       |
| `BUILD_OPENZINC_MOTIF`   | `OFF`   | Also build its graphical version (X11 and Motif)  |
| `BUILD_GCC_SH2`          | `ON`    | Build the `sh-elf` GCC cross-compiler for SH-2    |
| `BUILD_GCC_SH4`          | `OFF`   | Build the `sh-elf` GCC cross-compiler for SH-4    |

### Usage Examples

```bash
# Compile a C file into an executable named 'a.out'
./bin/kcc ../examples/hello.c

# Specify an output file name
./bin/kcc ../examples/hello.c -o my_program

# Enable verbose output to view compilation stages
./bin/kcc -v ../examples/hello.c

# Run the preprocessor only
./bin/kcc -E ../examples/hello.c

# Debug mode: print tokens and the AST
./bin/kcc -d ../examples/hello.c

# Show version and help
./bin/kcc --version
./bin/kcc --help
```

---

## Code Examples

### Advanced Types (`complex_types.c`)

```c
#include <stdio.h>

// Define a function pointer type
typedef int (*BinaryOp)(int, int);

// Functions to be used with the function pointer
int add(int a, int b) { return a + b; }
int multiply(int a, int b) { return a * b; }

int main() {
    long long huge_number = 9223372036854775807LL;
    float precision = 3.14159f;

    char message[] = "Advanced C Compiler";

    BinaryOp operations[] = {add, multiply};
    int result = operations[0](15, 3); // 15 + 3
    printf("Result: %d\n", result);

    int truncated = (int)42.7f;
    printf("Truncated float: %d\n", truncated);

    printf("Size of long long: %lu bytes\n", (unsigned long)sizeof(long long));
    return 0;
}
```

### Objective-C Example (`test.m`)

```objectivec
#import <Foundation/Foundation.h>

@interface Calculator : NSObject
@property (nonatomic, strong) NSString *name;
- (int)add:(int)a to:(int)b;
@end

@implementation Calculator
@synthesize name;

- (int)add:(int)a to:(int)b {
    return a + b;
}
@end

int main() {
    Calculator *calc = [[Calculator alloc] init];
    calc.name = @"MyCalculator";
    int result = [calc add:5 to:3];

    if (result == 8) {
        return 0;  // Success
    }
    return 1;
}
```

### Arrays and Pointers (`array_test.c`)

```c
#include <stdio.h>
#define SIZE 5

int main() {
    int numbers[SIZE] = {10, 20, 30, 40, 50};
    int matrix[2][3] = {{1, 2, 3}, {4, 5, 6}};

    for (int i = 0; i < SIZE; i++) {
        numbers[i] *= 2;
    }

    int *ptr = &numbers[0];
    *(ptr + 1) = 100;

    printf("numbers[1] = %d\n", numbers[1]);
    printf("matrix[1][2] = %d\n", matrix[1][2]);

    return 0;
}
```

---

## Project Structure

```
kcc/
├── CMakeLists.txt
├── include/
│   ├── kcc.h
│   ├── ast.h
│   ├── codegen.h
│   ├── lexer.h
│   ├── parser.h
│   ├── sh2_*.h            # Saturn (SH-2) codegen headers
│   ├── sh4_*.h            # Dreamcast (SH-4) codegen headers
│   ├── saturn_*.h         # Saturn hardware (SCU, SCSP, SMPC, VDP1/VDP2, CD)
│   ├── dreamcast_*.h      # Dreamcast hardware (AICA, GD-ROM, Maple, PVR, VMU)
│   └── ...
├── src/
│   ├── main.c             # Host (ARM64/x86-64) entry point
│   ├── main_saturn.c      # Placeholder that is not built
│   ├── main_dreamcast.c   # Sega Dreamcast entry point
│   ├── ast.c
│   ├── codegen.c
│   ├── host_codegen.c     # ARM64 and x86-64 code generator
│   ├── arm_tidy.c         # Shortens the ARM64 code
│   ├── multiarch_codegen.c
│   ├── sh2_*.c            # SH-2 codegen, optimizer, register allocator
│   ├── sh4_*.c            # SH-4 codegen, optimizer, register allocator
│   ├── saturn_*.c/.S      # Saturn runtime & hardware drivers
│   ├── dreamcast_runtime.c
│   ├── lexer.c
│   ├── parser.c
│   └── ...
├── saturn_sdk/            # Sega Saturn SDK (crt0, linker script, sources)
├── dreamcast_sdk/         # Sega Dreamcast SDK
├── openzinc_sdk/          # Windows for ARM64/x86-64 programs
├── toolchain/
│   ├── gcc-sh2/           # sh-elf GCC cross-toolchain build (SH-2)
│   └── gcc-sh4/           # sh-elf GCC cross-toolchain build (SH-4)
├── stdlib/
├── macros/                # Platform macro headers (apple, linux, android, posix, psx)
├── tests/
└── examples/
```

---

## Roadmap

### High Priority (C Language)

* [x] Complete arrays and pointers.
* [x] Full support for `struct`, `union`, `enum`, and `typedef`.
* [x] Full support for numeric types, function pointers, `sizeof`, and casting.
* [x] Implement `switch` statements.
* [x] Add support for `const` and `volatile` qualifiers.
* [x] Add support for `static` and `extern` storage classes.
* [x] Add support for semantic analysis.

### Retro Console Targets

* [x] SH-2 code from C (`-arch sh2`), without the items below.
* [x] SH-2 division and 64-bit integers.
* [ ] SH-2 floating point.
* [x] Build the Sega Saturn SDK with kcc.
* [x] A disc image for the Sega Saturn.
* [x] Sega Dreamcast (SH-4) code generator, runtime, and SDK integration.
* [x] Optional in-tree `sh-elf` GCC cross-toolchain builds for SH-2/SH-4.
* [ ] Dual SH-2 CPU (Saturn master/slave) codegen support.
* [ ] Expand hardware driver coverage (VDP1/VDP2, PowerVR, AICA, Maple).

### In Progress (Objective-C)

* [ ] Complete parsing for `[object method:param]` message-sending syntax.
* [ ] Implement property synthesis (`@synthesize`).
* [ ] Add protocol conformance checking.
* [ ] Begin integration with an Objective-C runtime (`objc_msgSend`).
* [ ] Parser development: `@interface`, `@implementation`, categories, protocols, memory management.
* [ ] Improve code generation and runtime support.
* [ ] ARC (Automatic Reference Counting) support (stubs).
* [ ] Enhanced preprocessor support (`#ifdef`, `#ifndef`, `#endif`, `#include`, `#import`).
* [ ] Foundation framework integration.

### Future Work (Compiler Internals)

* [ ] Optimization passes (constant folding, dead code elimination).
* [x] Improve standard library integration (`printf`, `malloc`, etc.).
* [ ] Enhance error reporting.
* [x] Comprehensive test suite.

---

## Known Limitations

* Objective-C support is **highly experimental**.
* ARM64 code is always shortened (values kept in registers, no needless instructions), but variables stay in memory. x86-64 code is not optimized (SH-2 code only gets a few simple shortenings).
* Limited standard library support.
* Inline assembly works on ARM64 and x86-64, but not every operand constraint is supported; the others are reported as errors.

---

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md) for the full guide. In short:

1. **Lexer**: Add token types in `include/lexer.h`, logic in `src/lexer.c`.
2. **Parser**: Add grammar rules in `src/parser.c`.
3. **AST**: Extend `include/ast.h` and `src/ast.c`.
4. **Code Generator**: Add ARM64, x86-64 and SH-2 support in `src/host_codegen.c` (SH-2 instructions are in `src/sh2_target.c`), or SH-4 support in `src/sh4_codegen.c`.
5. **Tests**: Write unit tests in `tests/`.

Please also review the [Code of Conduct](CODE_OF_CONDUCT.md).

---

## License

This project is open source.
See the `License` file for details.
