[![Discord](https://img.shields.io/discord/1583375681633648705?logo=discord&logoColor=white&label=Discord&color=5865F2)](https://discord.gg/5WRtHhyFj)

A C-like programming language made in the likeness of JoJo's Bizarre Adventure's Joseph Joestar.

The compiler is named Jonathan and is included in the releases section for Windows (jonathan.exe) and Linux (jonathan), with macOS support planned for a future release. Please keep in mind that I am doing this project on a whim and if you have some niche feature you want it will most likely be faster to add it yourself, it is open source after all. Still, feel free to ask for features. Jonathan now supports two modes from parser.c: a built-in tree-walking interpreter (jonathan run) for running .jc programs directly on your OS, and a bare-metal compiler (jonathan build, or the legacy jonathan file.jc shorthand) that targets 32-bit x86 (IA-32) assembly in output.s using .code32, ebp/esp stack frames, a 16 KB .bss stack, and a Multiboot2-compatible VGA text runtime at 0xB8000. Both modes share pre-flight semantic validation so undefined names, duplicate functions, and arity mismatches are caught before execution or assembly output. Long-term plans for x86_64 codegen and full OS integration are tracked separately from the current parser and backend.

Wryyyyyy😋

Run a Joseph C program

Windows:

jonathan.exe run program.jc


Linux:

./jonathan run program.jc


This executes the program directly using the built-in interpreter.

Build a Joseph C program

Windows:

jonathan.exe build program.jc


Linux:

./jonathan build program.jc


This writes the generated assembly to output.s. You can also pass -o <file> to change the output path, --target baremetal, -v to list parsed top-level statements, or --help.



## Disclaimer

Joseph C and Jonathan are unofficial, fan-made projects created purely for educational and entertainment purposes. This project is not affiliated with, endorsed by, sponsored by, or officially connected to Hirohiko Araki, Shueisha, David Production, Lucky Land Communications, or any other rights holders of *JoJo's Bizarre Adventure*. All references to *JoJo's Bizarre Adventure*, Joseph Joestar, Jonathan Joestar, and related characters or phrases remain the intellectual property of their respective owners.
