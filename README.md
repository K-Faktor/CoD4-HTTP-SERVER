# HTTP Server CoD4X Plugin

FastDL-style HTTP server for CoD4x.

- **`.iwd` files**
- **`.ff` files**
- **`usermaps/`**
- **`fs_game`**

## Preview

![](assets/preview.svg)

## Contents

- [Installing a compiled plugin](#installing-a-compiled-plugin)
- [Building from source](#building-from-source)
  - [Windows](#windows)
  - [Linux](#linux)
  - [Linux AMD64](#linux-amd64)
- [Cvars](#cvars)
- [Server config example](#server-config-example)
- [Startup examples](#startup-examples)

## Installing a compiled plugin

Copy the compiled file into your server **`plugins/`** folder.

Windows:

```text
<server root>/plugins/fastdl.dll
```

Linux:

```text
<server root>/plugins/fastdl.so
```

Add this line to **`server.cfg`**:

```cfg
loadplugin fastdl
```


## GitHub Actions

This repository builds against `callofduty4x/CoD4x_Server` because CoD4X plugin
headers are not vendored here.

The workflow in `.github/workflows/build.yml` produces:

- `fastdl-linux-i386` → `fastdl.so`
- `fastdl-windows-x86` → `fastdl.dll`

Manual run allows choosing a CoD4X ref:

```yaml
cod4x_ref: master
```

Do not strip release binaries. CoD4X checks plugin file information before
`OnInit()` runs.

## Building from source

### Windows

You need:
- **[CMake](https://cmake.org/download/)**
- **[MinGW-w64](https://www.mingw-w64.org/downloads/)**
- **`gcc`**
- **`g++`**
- **`binutils`**
- **`mingw32-make`**

Build:

```bat
cmake -S plugins/fastdlserver -B build-fastdl-win -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build-fastdl-win -j2
```

Result:
- **`fastdl.dll`**

Copy it to:

```text
<server root>/plugins/fastdl.dll
```

### Linux

You need:
- **[CMake 3.16+](https://cmake.org/download/)**
- **`g++`** with C++17 support
- **`make`**
- **`binutils`**

On Ubuntu or Debian you can install everything with:

```bash
sudo apt update
sudo apt install cmake g++ make binutils build-essential
```

Build:

```bash
cmake -S plugins/fastdlserver -B build-fastdl-linux -DCMAKE_BUILD_TYPE=Release
cmake --build build-fastdl-linux -j2
```

Result:
- **`fastdl.so`**

Copy it to:

```text
<server root>/plugins/fastdl.so
```

### Linux AMD64

This is the same build as Linux, just make sure you build it on a 64-bit
Linux system.

You need:
- **[CMake 3.16+](https://cmake.org/download/)**
- **`g++`** with C++17 support
- **`make`**
- **`binutils`**

Build:

```bash
cmake -S plugins/fastdlserver -B build-fastdl-linux-amd64 -DCMAKE_BUILD_TYPE=Release
cmake --build build-fastdl-linux-amd64 -j2
```

Result:
- **`fastdl.so`**

Copy it to:

```text
<server root>/plugins/fastdl.so
```

## Cvars

### **`query_port`**
HTTP port used by the server.

Default:

```cfg
set query_port "8080"
```

### **`query_mods`**
Controls how the `mods/` folder behaves.

- `0` = show only the current `fs_game`
- `1` = show all mods

If `fs_game` is empty and `query_mods` is `0`, the `mods/` folder is hidden.

## Server config example

**server.cfg**

```cfg
loadplugin fastdl
set query_port "8080"
set query_mods "0"
set sv_wwwBaseURL "http://127.0.0.1:8080/"
```

## Startup examples

Highlighted cvar: **`query_port`**

Windows:

**Startup line**

```text
"<your path>/cod4x18_dedrun.exe" +set net_port 28960 +set query_port 80 +set fs_game "mods/mod_name" +exec server.cfg +set g_gametype sd +map_rotate
```

Linux:

**Startup line**

```bash
./cod4x18_dedrun +set net_port 28960 +set query_port 80 +set fs_game "mods/mod_name" +exec server.cfg +set g_gametype sd +map_rotate
```
