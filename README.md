# Исправление видео Electra для GameNative

Mod (dll) for game PUKEY GODDESS SHOT TRICK that fixes GameNative incompatibility  when you have green screen instead of cutscenes and some gifs.

---

Tested only on Samsung S25 (snapdragon), (proton-11.0.2-arm64ec-13, Turnip Gen8 V30, DXVK 2.4.1-gplasync)

---

Vibecoded using GPT-6.2 Sol (XHigh) by two-sentence prompt and some wine log

## Installation

1. Build yourself or copy "version.dll" from releases in game folder
 * Open Container -> Go to D:/ (Downloads folder), copy version.dll
2. Paste version.dll to `PUKEY_GODDESS_SHOT_TRICK/Binaries/Win64` (near) `PUKEY_GODDESS_SHOT_TRICK-Win64-Shipping.exe`
3. Open container settings -> Environment. Add `WINEDLLOVERRIDES` with value `version=n,b`
4. Start the game. Green screen should be fixed!

## Building

### VS2022 MSVC
```
git clone https://github.com/notnekos/PUKEY_GODDESS_SHOT_TRICK_gamenative_fix
cd PUKEY_GODDESS_SHOT_TRICK_gamenative_fix
mkdir build
cd build
cl /nologo /std:c17 /W4 /WX /wd4054 /wd4055 /wd4191 /O2 /MT /LD ..\media_fix.c /link /OUT:version.dll /IMPLIB:ElectraFixImport.lib /Brepro /DYNAMICBASE /NXCOMPAT mfuuid.lib uuid.lib
```
