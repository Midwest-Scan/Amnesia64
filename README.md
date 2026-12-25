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

## Optional NVIDIA FleX simulation (Windows x64)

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
still builds without the SDK and starts without the runtime. Simulation
requires a compatible NVIDIA GPU and driver. Check `hpl.log` for diagnostics.

### Placing a FleX rigid body

Copy [wood_box02.flex](HPL2/examples/FleX/wood_box02.flex) into the game's
`entities/container/wood_box02/` directory alongside the original `.ent`.
Run the Level Editor built from this solution and open **Entities**. Select
**wood_box02.flex** in the container folder, place it above the floor,
and save the map. The entry without the extension is the normal Newton prop.
Test in Lux by firing fluid at the FleX box with **F6**.

The editor previews the original mesh without a solver. A placement uses
the existing map entity file index, ID, transform and active flag. No
Model Editor export or changes to `EntityTypes.cfg` are needed.

```xml
<Entity>
    <ModelData>
        <Mesh Filename="entities/container/wood_box02/wood_box02.dae" />
    </ModelData>
    <FlexRigidBody Mass="12" Stiffness="1" ParticleExpansion="0" Grabbable="true" />
    <UserDefinedVariables EntityType="FlexRigid" />
</Entity>
```

| Attribute | Meaning |
| --- | --- |
| `Filename` | Collada mesh in the game's resource paths. A bare filename resolves beside the asset. |
| `Mass` | Required positive mass in kg, distributed uniformly among the samples. |
| `Stiffness` | Shape matching strength in (0, 1]. Defaults to 1. |
| `ParticleExpansion` | Surface particle offset in metres along the sampled outward normal. Defaults to 0. Magnitude must be less than 0.0325 m. |
| `Grabbable` | Set to `true` to allow grabbing and throwing. Defaults to `false`. Applies to all placements of this asset. |

Use a closed, consistently wound triangle mesh without bones or animations.
All visible submeshes form one rigid body. Use finite, positive placement
scales. HPL2 samples the scaled mesh at 0.065 m spacing and reuses the result
within each physics world for matching mesh paths, scales and expansions.
Changing placement, mass or stiffness does not resample the mesh. The sample
box uses 845 particles at unit scale and 125 at half scale.

The sampler limits each axis to 128 cells, each mesh to 100,000 triangles
and the projected triangle tests to four million. Thin details can disappear
at this resolution. Invalid geometry, insufficient samples, missing runtime
or exhausted solver capacity cause the affected placement to be skipped and
logged. Inactive placements are skipped.

### Grabbing and throwing

The example box opts in. For an older copy, add `Grabbable="true"` to the
`FlexRigidBody` element and reload the map. Aim at the visible mesh within
normal grab reach. Using the default bindings, hold **left mouse** to pick it up,
scroll to adjust the distance, and hold **R** while moving the mouse to rotate.
Release **left mouse** to drop it or press **right mouse** to throw it.

Lux uses its usual position and rotation controllers and the wooden box's
grab settings. The asset mass affects player movement. While held, the body
ignores the holder and still collides with fluid, other FleX bodies and
Newton geometry. FleX props cannot push Newton bodies, support the player,
or trigger scripted prop interactions or collision effects.

Saves restore placements by ID with their position and rotation. A held box
reloads at rest with the player's hands free. Fluid is transient.

### FleX settings

Lux uses these defaults when the game's `config/game.cfg` has no FleX section.
To tune them, add this top-level element and restart Lux. Each attribute is
optional. A missing or invalid value falls back to its own default.

```xml
<FleX MaxParticles="16000" StaticFriction="0.4" DynamicFriction="0.4" />
```

`MaxParticles` sets the number of slots shared by fluid and rigid bodies in
each physics world. For example, set it to `32000` to double the budget.
The solver reserves memory when the first body or fluid is created. Larger
budgets use more GPU and host memory even when only a few particles are active.
The engine accepts whole numbers from 1 to 5,592,405 to keep neighbor buffer
sizes within a signed 32-bit byte count. Available memory can limit the
practical size further.

Static friction resists the start of sliding. Dynamic friction slows a sliding
body. Both accept finite, nonnegative numbers, including zero. They apply
to FleX rigid bodies and fluid touching Newton collision
geometry. Newton material properties and friction between FleX particles
remain unchanged.

### Fluid controls

During gameplay, aim into open space and press **F6** to launch 1,000 particles
at 3.8 m/s. If fewer than 1,000 slots are free, the entire emission is skipped.
**F7** clears fluid and preserves rigid bodies and their motion. Only fluid
particles appear as blue spheres.

### Engine integration

- `iPhysicsWorld::EmitFlexFluid(center, velocity, side)` spawns a cubic lattice of
  `side³` particles in world space at 0.065 m spacing. `ClearFlexParticles()`
  releases the solver if no rigid bodies remain.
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

The test covers XML validation, mesh sampling, cache reuse, pivot transforms,
throw velocity, spin, sliding friction, holder collision filtering, fluid and
rigid collisions, removal during motion, clearing, restarting and capacity.
It requires no game assets or window.
