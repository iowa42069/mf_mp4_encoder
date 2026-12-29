# MF MP4 Encoder

A small Windows command-line MP4 transcoder built on the Media Foundation Transcode API. It reads a media file supported by the installed Media Foundation source readers and writes an MP4 containing H.264 video and AAC audio.

## Requirements

- Windows 10 or later (Media Foundation available and enabled)
- MinGW-w64 GCC/G++ with Windows SDK-compatible Media Foundation headers and import libraries
- Build as a 64-bit executable on 64-bit Windows

This is C++ because Media Foundation exposes COM interfaces. You compile it with **g++**, not the C compiler driver `gcc`.

## Build with MinGW-w64

From this directory in Git Bash / MSYS2 MinGW 64-bit shell:

```sh
g++ -std=c++17 -O2 -Wall -Wextra -municode mf_mp4_encoder.cpp -o mfmp4.exe \
  -lmfplat -lmf -lmfuuid -lshlwapi -lole32 -lpropsys -luuid
```

`-municode` selects `wmain`, so paths containing non-ASCII characters are passed as Unicode. If your MinGW distribution does not ship the Media Foundation headers/import libraries, install/use a MinGW-w64 toolchain that includes the Windows SDK Media Foundation declarations and libraries; ordinary GCC alone does not provide them.

A matching `build.bat` is included for a MinGW `g++` available on `PATH`.

## Usage

```sh
mfmp4.exe input-file output.mp4
mfmp4.exe input-file output.mp4 1 5
```

Arguments:

1. Input media file
2. Output MP4 file
3. Optional AAC profile index (0-3, default 1)
4. Optional H.264 profile index (0-6, default 5)

Run `mfmp4.exe` without arguments to print the profile list.

The defaults are 48 kHz stereo AAC at 192 kb/s and H.264 Main at 720x576, 25 fps, 10 Mb/s. These are fixed output profiles, not automatic source-matching settings. Select a profile appropriate for your source. The installed Media Foundation codecs and the source format determine what can actually be decoded/encoded.

## Notes

- This uses Windows Media Foundation, not FFmpeg.
- It does not expose every encoder setting or guarantee hardware encoding. Media Foundation chooses the available encoder implementation.
- The tutorial's sample contains a frame-size call that passes the width for both width and height. This implementation passes the actual width and height.
- The output is MP4 with H.264/AAC; the input may be any format supported by the installed Media Foundation components.
