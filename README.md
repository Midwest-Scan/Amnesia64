# Amnesia 64
64-bit Windows port of Amnesia: The Dark Descent

## Key changes:
- Can be compiled in both 32-bit and 64-bit modes using Visual Studio 2026 with the v145 build tools.
- Single solution file for all projects (main game, HPL2, dependencies and editors). No need to compile the engine separately.
- The base game is self-contained. Optional NVIDIA FleX binaries live in a separate folder beside Lux.exe.
- Some libraries were changed, most notably:
	- SDL2 was upgraded from 2.0.4 to 2.0.12
	- alut was replaced with freealut
	- OpenAL Soft 1.25.2 is built from its bundled source and linked statically.
	- Newton Dynamics was upgraded from 2.08 to 2.32 (I simply couldn't find the source code for 2.08)
	- Fbx support is temporarily removed (I'm planning to re-implement it using OpenFBX)

## Building on Windows

Install Visual Studio 2026 with Desktop development with C++, the v145 toolset,
a Windows 10 or 11 SDK, and C++ CMake tools for Windows. A CMake version supporting
Visual Studio 18 2026 on `PATH` can also be used.

Open `Amnesia.sln` and build Debug or Release for x64 or x86. OpenAL Soft builds
automatically with the engine and needs no separate download or prebuilt library.
Executables and libraries are written to `x64/Debug` or `x64/Release` for x64,
and `Debug` or `Release` for x86.

See [OpenAL Soft build and update details](HPL2/dependencies/sources/OPENAL_SOFT.md).

## Optional NVIDIA FleX fluid test (Windows x64)

For a fresh checkout, run the following once from the repository root in PowerShell.

```powershell
.\HPL2\dependencies\Setup-FleX.ps1
```

The script downloads the header, CUDA binaries and license from a pinned
[NVIDIA FleX 1.2 revision](https://github.com/NVIDIAGameWorks/FleX/tree/b1ea0f87b72582649c935d53fd8531b1e7335160)
and verifies their SHA-256 hashes. For offline setup, supply
`-Archive C:\Downloads\FleX-master.zip`. The SDK stays in the ignored
`HPL2/dependencies/FleX` folder. No separate CUDA toolkit is needed.

Open or reload `Amnesia.sln` and build Lux in **Debug x64** or **Release x64**.
Both configurations stage the release CUDA runtime in `FleX\` beside the
executable. Keep that folder with the executable if you move it. The game
still builds without the SDK and starts without the runtime. Emitting fluid
requires a compatible NVIDIA GPU and driver. Check `hpl.log` for diagnostics.

During gameplay, aim into open space and press **F6** to launch 1,000 particles
at 3.8 m/s. Each press adds another block, up to 16,000 particles per world.
**F7** clears the particles and releases the solver. The blue spheres show
individual particles. Fluid is transient and resets on loading a save.

### Engine integration

- `iPhysicsWorld::EmitFlexFluid(center, velocity, side)` spawns a cubic lattice of
  `side³` particles in world space at 0.065 m spacing. `ClearFlexParticles()`
  releases the world’s FleX resources.
- Each world update advances FleX after Newton, using the world gravity and
  three solver substeps per tick. The first `GetFlexParticles()` after an update
  waits for the position readback. Rendering never advances the simulation.
- Collision uses active Newton bodies, including sleeping props and cached
  map meshes. Boxes, spheres and capsules use FleX primitives. Compound shapes
  are split into children. Other supported shapes use cooked Newton polygons.
  Moving colliders provide previous and current poses. Coupling is one-way,
  so the particles exert no force on Newton objects.

After building Lux, run the GPU integration test in a Visual Studio Developer
PowerShell from the repository root. Use the same configuration as Lux.

```powershell
MSBuild.exe HPL2\tests\FlexSmoke.vcxproj /t:Run /p:Configuration=Release /p:Platform=x64
```

The test uses a translated cached floor, a moving box and a rotated compound.
It also checks filtering, destruction, clearing, restarting and capacity without
requiring game assets or a window.
