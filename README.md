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

## Frame timing

The game runs at 60 fixed updates per second. With `LimitFPS` enabled, the
engine renders once per batch of updates and swaps buffers immediately after
the final render flush. It samples elapsed time at the start of each batch,
so a slow update cannot add more work to that batch. After six updates,
the timer drops any remaining whole steps and keeps the fractional step.

To test the timer with a simulated clock, run these commands from the
repository root in a Visual Studio Developer PowerShell after an x64 build.

```powershell
cl.exe /nologo /EHsc /IHPL2\core\include /Fox64\ /Fe:x64\LogicTimerTest.exe HPL2\tests\LogicTimerTest.cpp HPL2\core\sources\system\LogicTimer.cpp
.\x64\LogicTimerTest.exe
```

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

### Trying the Direct3D 11 solver

Run `.\HPL2\dependencies\Setup-FleX.ps1 -IncludeD3D11` and build Lux to
stage both runtimes. This switch also works with `-Archive`. The renderer
continues to use OpenGL with either solver.

In Visual Studio, add `HPL_FLEX_BACKEND=d3d11` to **Lux → Properties →
Debugging → Environment** for the configuration you launch. Restart the game
and check the FleX initialization line in `hpl.log` for `(D3D11)`. Remove
the entry or set it to `cuda` to restore the default. An invalid selection
or unavailable runtime disables FleX and logs a warning without switching
backends.

### Placing a FleX rigid body

Copy [wood_box02.flex](HPL2/examples/FleX/wood_box02.flex) into the game's
`entities/container/wood_box02/` directory alongside the original `.ent`.
Run the Level Editor built from this solution and open **Entities**. Select
**wood_box02.flex** in the container folder, place it above the floor,
and save the map. The entry without the extension is the normal Newton prop.
To test the box in Lux, press **F6** and hold **right mouse** to spray it.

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
| `ParticleExpansion` | Surface particle offset in metres along the sampled outward normal. Defaults to 0. Magnitude must be less than half the rest distance (0.0325 m by default). |
| `Grabbable` | Set to `true` to allow grabbing and throwing. Defaults to `false`. Applies to all placements of this asset. |

Use a closed, consistently wound triangle mesh without bones or animations.
All visible submeshes form one rigid body. Use finite, positive placement
scales. HPL2 samples the scaled mesh at the fluid rest distance (0.065 m by
default) and reuses the result within each physics world for matching mesh
paths, scales and expansions. Changing placement, mass or stiffness does
not resample the mesh. With default spacing the sample box uses 845 particles
at unit scale and 125 at half scale.

The Level Editor previews the mesh without a solver. It allows expansion
values compatible with any supported spacing. The game checks each placement
against the active spacing when loading the map.

The sampler limits each axis to 128 cells, each mesh to 100,000 triangles
and the projected triangle tests to four million. Thin details can disappear
at this resolution. Invalid geometry, insufficient samples, missing runtime
or exhausted solver capacity cause the affected placement to be skipped and
logged. Inactive placements are skipped.

### Placing a FleX soft body

Copy [servant_grunt_soft_body.flex](HPL2/examples/FleX/servant_grunt_soft_body.flex)
beside the watertight `servant_grunt_soft_body.dae` in
`custom_stories/NVIDIA FleX/entities/enemy/servant_grunt/`. The example
requires the edited, unrigged mesh. The original animated enemy mesh is
incompatible. Select the `.flex` asset in the Level Editor's **Entities**
browser. The editor previews the rest mesh. Lux simulates it as a prop
with no enemy AI.

```xml
<Entity>
    <ModelData>
        <Mesh Filename="servant_grunt_soft_body.dae" />
    </ModelData>
    <FlexSoftBody Mass="65" ParticleExpansion="0.012" Stiffness="0.5" ClusterSpacing="1.5" ClusterRadius="2.5" Grabbable="true" />
    <UserDefinedVariables EntityType="FlexSoft" />
</Entity>
```

Pair `FlexSoftBody` with `FlexSoft` and `FlexRigidBody` with `FlexRigid`.
Both accept `Mass`, `ParticleExpansion` and `Grabbable` as described above.
Soft bodies use overlapping shape-matching clusters. Each region tries to
recover its own rest shape while the body bends between regions.

| Soft body setting | Meaning |
| --- | --- |
| `Stiffness` | Strength of each cluster in (0, 1]. Defaults to 0.5. |
| `ClusterSpacing` | Separation of cluster seeds in particle spacings, from 1 to 4. Defaults to 1.5. |
| `ClusterRadius` | Neighborhood radius in particle spacings, from 1.5 to 6 and at least `ClusterSpacing`. Defaults to 2.5. |

The sampler fills the volume and adds surface samples to cover thin parts.
Use one connected shell and leave enough detail for overlapping clusters.
If sampling leaves disconnected parts, reduce particle spacing or increase
cluster radius. Very large neighborhoods can link nearby limbs. Each asset
is limited to 16,384 clusters and one million cluster memberships.

At unit scale and the default 0.065 m spacing, the edited Grunt uses
1,060 particles in 244 clusters. A particle shared by several clusters
counts once. Matching instances reuse the sampled rest shape but have
independent simulation and vertex buffers. The example expands surface
samples by 12 mm to improve contact with the floor. Reduce this offset
if particle spacing is 0.024 m or less. The visible skin can still extend
beyond the collision particles during impacts.

### Grabbing and throwing

Both examples opt in. For other assets, add `Grabbable="true"` to the
body element and reload the map. Aim at the visible mesh within
normal grab reach. Using the default bindings, hold **left mouse** to pick it up,
scroll to adjust the distance, and hold **R** while moving the mouse to rotate.
Release **left mouse** to drop it or press **right mouse** to throw it.

Lux uses its usual position and rotation controllers and the wooden box's
grab settings. The asset mass affects player movement. While held, the body
ignores the holder and still collides with fluid, other FleX bodies and
Newton geometry. FleX props cannot push Newton bodies, support the player,
or trigger scripted prop interactions or collision effects.

Grabbing a soft body drives only the cluster nearest the picked surface.
The rest remains free to bend. Throwing launches the whole body.
Saves restore placements by ID with their position and rotation. Soft
bodies return to their undeformed shape at the saved central cluster pose.
Held objects reload at rest with the player's hands free. Fluid is transient.

### Placing fluid in the Level Editor

Choose **Areas** and select **FleX**, then draw a box. Select it and open the
**Area** tab to set **Flow Behavior**. Geometry and Inflow have a single
arrow pointing along local +Z. Rotate the box to aim it. **Initial Velocity**
sets the speed along that axis in m/s (0 to 15). Leave space in front of
the outlet for the layers emitted in a single update, especially at high
speeds.

Direction arrows stay about the same size on screen as you zoom. Particle
previews use the actual spacing in the world.

| Flow Behavior | Effect | Selected viewport |
| --- | --- | --- |
| Geometry | Fill the box once on activation. The default speed is zero. | `Particles: count / capacity` for the selected volume |
| Inflow | Emit layers from the +Z face. The starting speed is 1 m/s. Zero stops the flow. | Flow rate in particles/s and solver capacity |
| Outflow | Remove fluid crossing the box, including fast particles crossing a thin drain. Rigid and soft bodies are unaffected. | Orange outline with six inward arrows |

**Edit > FleX settings** edits the current level. New levels and older maps
without FleX settings start with the engine defaults shown below. **Apply**
updates previews and particle counts immediately and supports Undo and Redo.
Every full map save writes all five tabs to a `<FleX>` element under
`<MapData>`. Reopening the level restores those values. The editor never
reads or writes the player's FleX preferences.

The preview uses the fluid rest distance (radius times rest distance ratio).
The grid fits whole cells in each dimension. A 1 m cube at the default
0.065 m spacing holds 15 x 15 x 15 = 3,375 particles. An inflow of that
width and height at 1 m/s targets 225 / 0.065 or about 3,462 particles per
simulation second. Reducing the spacing increases both numbers. Large
previews sample up to 65,536 markers while the counts use the full grid.

Saving a map checks active Geometry areas, rigid bodies and soft bodies against the
shared capacity and estimates whether one simultaneous layer from each
active inflow will fit. A warning in the viewport and log still lets you
save. The check assumes empty space. Overlapping sources, drains and
obstructions can reduce the actual count. A fill that cannot fit is skipped.
An inflow drops layers it cannot fit and resumes when space opens up.

Scripts can toggle an area with `SetEntityActive`. Reactivating Geometry
requests a new fill. Saves keep the area definitions and active flags.
Loading a save recreates active fills and resumes inflows and drains.
Individual fluid particles remain transient.

### FleX settings

Press the **backquote / tilde** key (below Esc on a US keyboard) during play
or in a menu to open **FleX settings**. The simulation keeps running during
play. **Apply** validates all five tabs. **Defaults** fills in the engine
values below. **Close**, **Esc** or the same hotkey discards unapplied edits.

- **Maps with FleX settings** use the level's values. In-game edits apply
  only to that map until you quit Lux. Reloading or revisiting the map in
  the same session keeps those edits. The map and player preferences stay
  unchanged. After changing settings in-game, restart Lux to test a revised
  settings block from the editor. Missing or invalid fields in a partial
  block use engine defaults.
- **Maps without FleX settings**, including the original campaign, use the
  player's preferences. An empty block or one with no valid settings also
  falls back to those preferences. **Apply** here or with no map loaded
  saves to `main_settings.cfg`, even when automatic saving on exit is disabled.

On **Rendering**, click **Pick...** or the scattering color swatch to open the HPL2
color picker. Choose a color visually, edit HSB or RGB values, or enter
six hexadecimal digits (`RRGGBB`). **OK** updates the swatch. **Cancel** or **Esc**
keeps the previous color. Choose **Apply** in the settings panel to use
the color. Opening the picker preserves the original RGB precision.

Lux stores player preferences in a top-level `<FleX>` element in
`Documents\Amnesia\Main\main_settings.cfg`, shared across player profiles.
To keep settings from an older build, move that element from `config/game.cfg`
to `main_settings.cfg` once with Lux closed. Maps and `main_settings.cfg`
use the same attributes and validation rules.

```xml
<FleX Adhesion="0" Cohesion="0.025" Viscosity="0.1" SurfaceTension="0"
      Gravity="-9.81" TimeScale="1" Radius="0.1"
      StaticFriction="0" DynamicFriction="0.1" ParticleFriction="auto"
      VorticityConfinement="0" RestDistanceRatio="0.65" CollisionDistanceRatio="0.5"
      Iterations="4" Substeps="3" PlayerCollision="true" MaxParticles="100000"
      SurfaceRendering="true" ScreenSpaceReflections="true" Caustics="true"
      GGX="true" SurfaceRoughness="0.18" Turbidity="0"
      Smoothing="1" AnisotropyScale="1.25" ScatteringColor="0.35 0.32 0.24"
      DiffuseParticles="true" MaxDiffuseParticles="16384" DiffuseScale="0.16"
      DiffuseOpacity="0.5" DiffuseThreshold="10000" DiffuseLifetime="2"
      DiffuseBuoyancy="1" DiffuseDrag="0.8" DiffuseBallistic="4" />
```

**Physics** controls fluid behavior. Adhesion attracts fluid to solid surfaces,
cohesion draws fluid particles together, viscosity resists flow and surface
tension helps form droplets. **Gravity Y** sets FleX's vertical acceleration
in m/s^2 (-50 to 50, default -9.81). Zero disables gravity for FleX. Newton
gravity is unaffected. Time scale changes the simulated time per 60 Hz tick
(0.01 to 2). Zero pauses FleX and releases any held FleX object. Paused
objects still block interactions through their visible meshes. Newton and
the rest of the game keep running.

**Advanced** controls friction, vorticity confinement and particle spacing.
Static and dynamic friction affect starting and continuing a slide against
Newton geometry. Particle friction acts between FleX particles. Leaving it
on **Auto** tracks 10% of dynamic friction (0.01 by default). Clear **Auto**
to set a fixed value, including zero. All three accept finite, nonnegative
values. Newton material settings are independent.

Radius is the interaction distance in metres (0.02 to 0.5). The rest distance
is 0.5 to 1 times the radius. Collision distance is 0.1 to 1 times the rest
distance. The panel shows both distances in metres. At fixed ratios, halving
the radius takes roughly eight times as many particles to fill the same volume.
Coarse spacing may leave thin meshes with too few samples.

**Performance** sets the iterations per substep and substeps per tick (1 to 10
each). Increasing either costs GPU time. Disabling **Player collision** lets
Fluid, rigid bodies and soft bodies pass through the player. NPCs, other colliders
and grabbing remain available.

Fluid, rigid and soft samples share the `MaxParticles` budget. Spray, foam and
bubbles have a separate `MaxDiffuseParticles` pool. Once the world has a
solver or cached body samples, changing either particle limit, the
radius or either distance ratio shows a red notice on every tab. Reload the
map after applying to use the new values. In worlds with only fluid and no
cached body samples, **F7** also releases the solver so the next emission
uses the requested settings. Other changes take effect on **Apply** without
clearing the simulation.

The solver reserves memory when the first body or fluid is created. Larger
budgets use more GPU and host memory even when only a few particles are active.
The primary limit accepts whole numbers from 1 to 5,592,405 to keep neighbor buffer
sizes within a signed 32-bit byte count. Available memory can limit the
practical size further.

The water renderer reserves one quad per `MaxParticles` slot when a map
loads with an active FleX solver. Maps without a solver defer this allocation
until the first fluid draw. Clearing and refilling the water reuses the
buffer. Only active particles are updated and drawn.

At 100,000 slots, the surface mesh uses about 24 MiB each in host and GPU
memory. Debug spheres alone use about 10 MiB each.

### Diffuse particles

The **Diffuse** tab controls the small droplets, foam and bubbles that FleX
generates in turbulent water. These particles follow the liquid without
applying forces to it. They cannot be grabbed and do not count toward a
level's fluid budget. **F7** clears both the water and the spray.

Unchecking **Enable spray and foam** grays out the other diffuse controls.
The particle limit rounds up to a multiple of 256 when you press Enter,
leave the field or apply the settings. For example, entering 50,000 sets
the limit to 50,176. Maps and player preferences use this same value on
both CUDA and D3D11.

| Setting | Effect |
| --- | --- |
| `DiffuseParticles` | Enable the effect. Switching it off clears existing spray immediately. The solver keeps its reserved slots so you can switch it back on during play. |
| `MaxDiffuseParticles` | Reserve 256 to 1,048,576 diffuse slots per solver. The default is 16,384. |
| `DiffuseScale` | Droplet radius as a multiple of the rest distance, from 0.01 to 2. |
| `DiffuseOpacity` | Opacity from 0 to 1. Zero hides spray while it continues to simulate. |
| `DiffuseThreshold` | Higher values require a more energetic splash. The maximum is 1,000,000. Set to zero to stop spawning and let existing particles fade. |
| `DiffuseLifetime` | Maximum lifetime in simulated seconds, from 0.01 to 30. Values shorter than one simulation tick can expire before the first draw. |
| `DiffuseBuoyancy` | Strength of the force opposing gravity in water, from 0 to 10. |
| `DiffuseDrag` | How strongly droplets follow nearby fluid, from 0 to 10. |
| `DiffuseBallistic` | Fluid neighbor count below which a droplet moves freely as spray, from 0 to 96. Lower values keep more foam moving with shallow water. |

Lux stretches fast droplets along their motion and fades bubbles below
the visible water surface. Diffuse particles are visual tracers. They can
pass through solid geometry, which hides them from view while it lies
between them and the camera. Outflow areas hide tracers inside their bounds.
Draining all fluid clears the remaining tracers.

### Liquid rendering

Lux draws a continuous water surface by default. The shader sources are
embedded in the executable. These settings only affect how the fluid looks.

| Setting | Effect |
| --- | --- |
| `SurfaceRendering` | Set to `false` to view the raw particles as blue spheres and skip the surface passes and extra solver outputs. |
| `ScreenSpaceReflections` | Set to `false` to skip reflection tracing while keeping refraction, absorption and highlights. |
| `Caustics` | Set to `false` to skip spotlight caustics. This works independently of reflections. |
| `GGX` | Enables Cook–Torrance highlights and exact air–water Fresnel reflectance. Set to `false` to restore the previous Phong highlights and reflection curve. |
| `SurfaceRoughness` | GGX roughness from `0` to `1`, default `0.18`. Larger values broaden highlights and soften screen-space reflections. Zero keeps reflections sharp. Only the highlights use a minimum roughness of `0.1` for numerical stability. |
| `Turbidity` | Additional light extinction per metre of water. Accepts finite, nonnegative values. The default of `0` keeps the water clear. Try `0.5` for light sediment or `1.5` for murky water. |
| `ScatteringColor` | Tint of light scattered by suspended particles. Supply three space-separated RGB values from `0` to `1`. Defaults to `0.35 0.32 0.24` and has no effect at zero turbidity. |
| `Smoothing` | FleX position smoothing from `0` to `1`. Zero uses the original particle centers. The screen-space depth filter still runs. |
| `AnisotropyScale` | Nonnegative FleX scale for the three particle axes. Zero uses spherical samples. The renderer limits extreme shapes to keep the surface stable. |

The renderer snapshots the lit opaque scene before translucent objects draw.
It filters the nearest fluid depth, accumulates thickness up to solid geometry
and reconstructs normals for refraction and reflection. Reflections fade into
an approximate environment when a ray leaves the screen or misses visible
geometry. Transparent objects and off-screen geometry cannot appear in these
reflections. The surface represents the front layer of the fluid.

With GGX enabled, reflection and refraction use a water refractive index of
1.333. At normal incidence the surface reflects about 2% of the light.
Reflectance increases toward grazing angles.

For rough reflections, Lux traces one ray and samples a mipmap of the lit
scene at the hit point. Roughness, ray travel distance and viewing angle
determine the size of the reflection cone. Lux narrows the filter near
depth discontinuities to limit color bleeding. Refraction stays at full
resolution. The renderer skips mipmap generation when GGX or SSR is off,
roughness is zero, or the driver lacks `GL_ARB_shader_texture_lod`.
Drivers without that extension retain sharp screen-space reflections.

Caustics use one visible spotlight overlapping the liquid, favoring brighter,
closer lights. Point and box lights still illuminate the room normally.
Lux reconstructs the water from the spotlight, refracts a grid of rays and
compares their projected areas with and without water. It applies the change
to the spotlight's diffuse lighting before refraction and reflection, using
the original falloff, gobo and shadow map where available.

Turbidity uses the accumulated water thickness along the view ray to fade
submerged detail toward the lit scattering color. It works with caustics
and reflections disabled. When caustics are enabled, Lux also attenuates
the incoming spotlight along each refracted ray. This assumes continuous
water from the entry surface to the receiver, so air gaps under splashes
can make the caustics too dim.

Floors, walls and props can receive caustics. The ray search uses visible
opaque depth and extends about four metres from the water surface. Hidden
surfaces and objects outside the view can be missed. For a spotlight with
shadows enabled, Lux skips the effect if the renderer has recycled its
shadow map. An unshadowed spotlight can still generate caustics. If the
optional caustic shaders or targets fail to initialize, water rendering
continues without them.

If the GPU cannot create the surface shaders or floating-point render targets,
Lux logs a warning and uses the sphere renderer. Missing native smoothing or
anisotropy data falls back independently to raw centers or spherical samples.

### Fluid controls

Press **F6** to toggle the FleX gun. With your hands free, tap **right mouse**
to fire or hold it for a continuous stream along your line of sight. The wheel
adjusts the speed by 1 m/s per step from 0 to 15 m/s. Zero stops the flow.
The speed starts at 3 m/s each time Lux launches. The gun stays in its
current mode and keeps its speed across map changes and reloads. Press
**right mouse** again to start a new stream after a transition.

While the gun is on, the upper left shows its inflow velocity in m/s.
Enable **F1 > Show FleX info** in the debug toolbar to see particle counts
against the current world's limits. **Particles** includes fluid, rigid
and soft samples. **Diffuse** shows the separate pool when spray and foam
are enabled. Pending limits appear here once the solver is recreated.

With the gun on or off, hold **left mouse** on liquid within normal grab reach.
The selected particle draws in nearby water to form a ball. With the default
particle spacing, it gathers from within 55 cm and holds up to 169 particles
in a ball roughly 22 cm in radius. A small droplet can grow as you move it
through more water. The grab never creates extra liquid.

Nearby interactable objects take priority. While holding water or a prop,
scroll to adjust its distance, release **left mouse** to drop it or press
**right mouse** to throw it. The water flows freely again on release. Press
**right mouse** again to resume spraying.

**F7** stops the gun's current stream and clears fluid. Rigid and soft bodies keep their
motion. Geometry stays empty until reactivated or reloaded. Active map inflows
continue emitting.

### Engine integration

- `iPhysicsWorld::QueueFlexStream(nozzle, speed)` requests one simulation step
  of circular inflow along local +Z. The nozzle spans eight cells and emits
  up to 52 particles per layer. Map sources have priority for available slots.
  `EmitFlexFluid(center, velocity, side)` spawns a cubic lattice of
  `side³` particles at the active rest distance. `ClearFlexParticles()`
  releases the solver if no rigid bodies, soft bodies or running inflows remain.
- Each unpaused FleX update runs after Newton with the configured time scale,
  gravity and solver substeps. The first `GetFlexParticles()` after an update
  waits for the position readback. `GetFlexSurfaceParticles()` supplies cached
  render centers and three world-space semi-axes per fluid particle. Both
  queries exclude rigid and soft samples. Rendering never advances the simulation.
- Collision uses active Newton bodies, including sleeping props and cached
  map meshes. Boxes, spheres and capsules use FleX primitives. Compound shapes
  are split into children. Other supported shapes use cooked Newton polygons.
  Moving colliders provide previous and current poses. Coupling is one-way,
  so the particles exert no force on Newton objects.

After building Lux, run the GPU integration test in a Visual Studio Developer
PowerShell from the repository root. Use the same configuration as Lux.
To test Direct3D 11, set `$env:HPL_FLEX_BACKEND = 'd3d11'` in that shell
before running the command. Use `Remove-Item Env:HPL_FLEX_BACKEND` afterward
to restore the default.

```powershell
MSBuild.exe HPL2\tests\FlexSmoke.vcxproj /t:Run /p:Configuration=Release /p:Platform=x64
```

The test covers map settings round trips, session isolation, surface readback,
smoothing, anisotropy, diffuse emission, capacity and expiry, live water shading settings, XML validation,
mesh sampling, cache reuse, pivot transforms,
stream direction and timing, gathering water around obstacles and outflows, throw velocity,
spin, sliding friction, holder collision filtering, fluid and
rigid collisions, soft cluster sampling, bending, local grips, throws,
removal during motion, clearing, restarting, capacity,
custom spacing, gravity, pause and resume, and player collision filtering.
It requires no game assets or window.
