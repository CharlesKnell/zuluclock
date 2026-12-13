Zulu Clock 1.1 - native Windows dual clock (local + Zulu/UTC)

RUN
  Double-click ZuluClock.exe. No install, no runtime. Windows 10 (1607+) or 11, 64-bit.
  It's unsigned, so SmartScreen may say "Windows protected your PC":
  click "More info" -> "Run anyway" (first launch only).

USE
  Right-click anywhere for options, or press:
    H  12/24-hour local time     S  show/hide seconds
    T  always on top             C  copy Zulu time (also Ctrl+C)
  Resize the window freely: wide = side by side, tall = stacked.
  The taskbar button shows the current Zulu time.
  Settings and window position: HKCU\Software\ZuluClock

BUILD FROM SOURCE (MinGW-w64, e.g. MSYS2 "pacman -S mingw-w64-x86_64-gcc")
  windres zuluclock.rc -O coff -o zuluclock_res.o
  gcc -O2 -s -static -municode -mwindows zuluclock.c zuluclock_res.o -o ZuluClock.exe -luser32 -lgdi32 -ladvapi32 -ldwmapi
