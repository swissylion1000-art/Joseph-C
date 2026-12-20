[![Discord](https://img.shields.io/discord/1583375681633648705?logo=discord&logoColor=white&label=Discord&color=5865F2)](https://discord.gg/5WRtHhyFj)

A C-like programming language made in the likeness of JoJo's Bizarre Adventure's Joseph Joestar.

The compiler is named Jonathan and is included in the releases section for Windows and Linux.
Please keep in mind that i am doing this project on a whim and if you have some niche feature you want it will most likely be faster to add it yourself, it is open source after all. But don't feel like you cant ask for features either.
Jonathan currently targets 32-bit x86 (IA-32) assembly in `output.s`, using `.code32`, `ebp`/`esp` stack frames, and a Multiboot2-compatible VGA text runtime. Long-term plans for x86_64 codegen and full OS integration are tracked separately from the current parser and backend.

Wryyyyyy😋

## Build a Joseph C program

Windows:

```sh
jonathan.exe program.jc
```

Linux:

```sh
./jonathan program.jc
```

This writes the generated assembly to `output.s`.

## Disclaimer

Joseph C and Jonathan are unofficial, fan-made projects created purely for educational and entertainment purposes. This project is not affiliated with, endorsed by, sponsored by, or officially connected to Hirohiko Araki, Shueisha, David Production, Lucky Land Communications, or any other rights holders of *JoJo's Bizarre Adventure*. All references to *JoJo's Bizarre Adventure*, Joseph Joestar, Jonathan Joestar, and related characters or phrases remain the intellectual property of their respective owners.
