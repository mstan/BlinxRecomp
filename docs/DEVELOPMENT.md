# Developer build

Blinx supplies its original-image identity, binding data, discovery seeds,
recovery extents and compiled title hooks. XboxLLR owns generation, compilation,
the launcher, mods and player packaging. Initialize the pinned recursive
submodules, then use the engine driver from this repository:

```powershell
python xboxlle/tools/build_title.py --title game.toml --image <original.iso> --paths <private-inputs.json> --work-root <build-root> --cache <shared-cache> --profile OPTIMIZED --jobs 4
```

The player receives compiled game code and selects the original ISO/XISO or
extracted XBE in the normal launcher. Asset extraction is automatic. No compiler
or first-run build flow belongs in a player package. Original inputs stay read-only.

Private paths may declare EEPROM, signing-kernel and complete extracted media
inputs. The engine creates isolated working console settings and state in the
build tree; preserve the console identity with its native saves. Packaging uses
the shared `xboxlle/tools/native_release_package.py` source pipeline.

The default definition selects native scheduling, calendar, input, files,
memory and display services. Original device execution remains the engine’s
explicit named root `REFERENCE` build, with its documented original inputs
and dependencies. It is never the player default or a runtime switch.

For a built candidate, use the shared native_title.py run command with its
recorded paths, generated directory and build directory, `--profile OPTIMIZED`
and `--launcher`. Hidden automation additionally requires the existing scripted
Play interface. Close it through the runtime interface; elapsed-time kill
cutoffs are unsupported. Existing gameplay coverage and limits remain recorded
in [STATUS.md](STATUS.md).
