// SPDX-License-Identifier: GPL-3.0-or-later
// Headless integration test. Requires a real FleX runtime and GPU.
#include "impl/CollideShapeNewton.h"
#include "impl/LowLevelPhysicsNewton.h"
#include "impl/PhysicsWorldNewton.h"
#include "impl/FlexWorld.h"
#include "resources/EntityLoader_Flex.h"
#include "resources/FlexConfig.h"
#include "resources/XmlDocument.h"
#include "FlexMeshTests.h"
#include "math/Math.h"
#include "physics/CharacterBody.h"
#include "physics/Physics.h"
#include "physics/PhysicsBody.h"
#include "resources/BinaryBuffer.h"
#include "system/LowLevelSystem.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>

using namespace hpl;

namespace
{
	void Check(bool condition, const char* message)
	{
		if (!condition) throw std::runtime_error(message);
	}

	iPhysicsBody* CreateFloor(cPhysicsWorldNewton& world)
	{
		// Use the map cache path, with a world-space translation and no renderer.
		const float vertices[] = { -8,0,8, -8,0,-8, 8,0,-8, 8,0,8 };
		const unsigned int indices[] = { 0,1,2, 2,3,0 };
		cCollideShapeNewton mesh(eCollideShapeType_Mesh, 0, nullptr, world.GetNewtonWorld(), &world);
		mesh.CreateFromVertices(indices, 6, vertices, 3, 4);
		cBinaryBuffer cache;
		world.SaveMeshShapeToBuffer(&mesh, &cache);
		cache.SetPos(0);
		iPhysicsBody* floor = world.CreateBody("Cached floor", world.LoadMeshShapeFromBuffer(&cache));
		floor->SetPosition(cVector3f(0, 1, 0));
		return floor;
	}

	void Step(iPhysicsWorld& world, int ticks, size_t count)
	{
		for (int i = 0; i < ticks; ++i)
			world.Update(1.0f / 60.0f);
		Check(world.GetFlexParticles().size() == count, "Unexpected particle count");
		for (const auto& p : world.GetFlexParticles())
			Check(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z), "Nonfinite particle");
	}

	void CheckContact(const char* label, float y, float surface)
	{
		std::printf("%s: particle %.4f m, surface %.4f m\n", label, y, surface);
		Check(std::abs(y - surface - cFlexSettings().GetCollisionDistance()) < 0.01f,
			"Particle missed the expected surface");
	}

	void CheckCompound(cPhysicsWorldNewton& world)
	{
		// The probe only hits if both the offset and the long axis rotate.
		cMatrixf right = cMath::MatrixTranslate(cVector3f(1, 0, 0));
		cMatrixf left = cMath::MatrixTranslate(cVector3f(-1, 0, 0));
		tCollideShapeVec children = {
			world.CreateBoxShape(cVector3f(1.4f, 0.5f, 0.3f), &right),
			world.CreateSphereShape(0.3f, &left)
		};
		auto* prop = world.CreateBody("Rotated compound", world.CreateCompundShape(children));
		cMatrixf pose = cMath::MatrixRotateY(kPi2f);
		pose.SetTranslation(cVector3f(1, 2, 1));
		prop->SetMatrix(pose);
		const cVector3f probe = cMath::MatrixMul(pose, cVector3f(1.5f, 1, 0));
		Check(world.EmitFlexFluid(probe, 0, 1), "Could not emit compound probe");
		Step(world, 60, 1);
		CheckContact("Rotated compound", world.GetFlexParticles()[0].y, 2.25f);
		prop->SetCollideFlags(0);
		Step(world, 60, 1);
		CheckContact("Collision mask cleared", world.GetFlexParticles()[0].y, 1);
		world.DestroyBody(prop);
		world.ClearFlexParticles();
	}

	void CheckAsset()
	{
		cXmlElement root("Entity", nullptr);
		cFlexAsset asset;
		tString error;
		Check(!asset.Parse(&root, error), "Missing XML elements accepted");
		root.CreateChildElement("UserDefinedVariables")->SetAttribute("EntityType", "FlexRigid");
		auto* mesh = root.CreateChildElement("ModelData")->CreateChildElement("Mesh");
		mesh->SetAttribute("Filename", "box.dae");
		auto* body = root.CreateChildElement("FlexRigidBody");
		for(auto mass : {"", "nan", "-1", "3kg", "0", "inf"})
		{
			body->SetAttribute("Mass", mass);
			Check(!asset.Parse(&root, error), "Bad mass accepted");
		}
		body->SetAttribute("Mass", "12");
		Check(asset.Parse(&root, error) && asset.mfStiffness == 1 && asset.mfExpansion == 0 && !asset.mbGrabbable,
			"Unexpected defaults");
		body->SetAttribute("Grabbable", "true");
		Check(asset.Parse(&root, error) && asset.mbGrabbable, "Grab opt-in ignored");
		body->SetAttribute("Grabbable", "sometimes");
		Check(!asset.Parse(&root, error), "Invalid Grabbable accepted");
		body->SetAttribute("Grabbable", "false");
		Check(asset.Parse(&root, error) && !asset.mbGrabbable, "Grab opt-out ignored");
		body->SetAttribute("Stiffness", "1.1");
		Check(!asset.Parse(&root, error), "Excess stiffness accepted");
		body->SetAttribute("Stiffness", "0.9");
		body->SetAttribute("ParticleExpansion", "-2");
		Check(!asset.Parse(&root, error), "Excess expansion accepted");
		body->SetAttribute("ParticleExpansion", "0.04");
		Check(asset.Parse(&root, error) && asset.Parse(&root, error, 0.1f),
			"Editor rejected an expansion valid for a coarser grid");
		Check(!asset.Parse(&root, error, cFlexSettings().GetSpacing()),
			"Runtime accepted expansion larger than half the active spacing");
		body->SetAttribute("ParticleExpansion", "0.012");
		Check(asset.Parse(&root, error), "Valid asset rejected");
		mesh->SetAttribute("Filename", "box.ent");
		Check(!asset.Parse(&root, error), "Invalid mesh type accepted");
		mesh->SetAttribute("Filename", "soft.dae");
		root.GetFirstElement("UserDefinedVariables")->SetAttribute("EntityType", "FlexSoft");
		Check(!asset.Parse(&root, error), "Soft type accepted rigid constraints");
		auto* soft = root.CreateChildElement("FlexSoftBody");
		soft->SetAttribute("Mass", "65");
		Check(!asset.Parse(&root, error), "Ambiguous body definitions accepted");
		root.DestroyChild(body);
		Check(asset.Parse(&root, error) && asset.mbSoft && !asset.mbGrabbable &&
			asset.mfStiffness == 0.5f, "Unexpected soft body defaults");
		soft->SetAttribute("Grabbable", "true");
		soft->SetAttribute("ClusterSpacing", "2");
		soft->SetAttribute("ClusterRadius", "1.5");
		Check(!asset.Parse(&root, error), "Insufficient cluster radius accepted");
		soft->SetAttribute("ClusterRadius", "2.5");
		Check(asset.Parse(&root, error) && asset.mbGrabbable && asset.mfClusterSpacing == 2,
			"Valid grabbable soft body rejected");
		auto* duplicate = root.CreateChildElement("FlexSoftBody");
		Check(!asset.Parse(&root, error), "Duplicate body accepted");
		root.DestroyChild(duplicate);
		soft->SetAttribute("ClusterSpacing", "nan");
		Check(!asset.Parse(&root, error), "Nonfinite cluster spacing accepted");
	}

	void CheckMapSettings()
	{
		cFlexSettings authored;
		authored.mfAdhesion = 0.3f;
		authored.mfCohesion = 0.2f;
		authored.mfViscosity = 2.5f;
		authored.mfSurfaceTension = 0.4f;
		authored.mfGravity = -3.5f;
		authored.mfTimeScale = 0;
		authored.mfRadius = 0.12345678f;
		authored.mfStaticFriction = 0.7f;
		authored.mfDynamicFriction = 0.5f;
		authored.mbAutoParticleFriction = false;
		authored.mfParticleFriction = 0;
		authored.mfVorticityConfinement = 12;
		authored.mfRestDistanceRatio = 0.8f;
		authored.mfCollisionDistanceRatio = 0.25f;
		authored.mlIterations = 7;
		authored.mlSubsteps = 2;
		authored.mbPlayerCollision = false;
		authored.mlMaxParticles = 12345;
		authored.mbSurfaceRendering = authored.mbScreenSpaceReflections = false;
		authored.mbCaustics = authored.mbGGX = false;
		authored.mfSurfaceRoughness = 0.9f;
		authored.mfTurbidity = 3;
		authored.mfSmoothing = 0.75f;
		authored.mfAnisotropyScale = 2;
		authored.mvScatteringColor = cVector3f(0, 0.7654321f, 1);
		authored.mbDiffuseParticles = !authored.mbDiffuseParticles;
		authored.mlMaxDiffuseParticles = 4096;
		authored.mfDiffuseScale = 0.33f;
		authored.mfDiffuseOpacity = 0.9f;
		authored.mfDiffuseThreshold = 0.125f;
		authored.mfDiffuseLifetime = 3.75f;
		authored.mfDiffuseBuoyancy = 0.6f;
		authored.mfDiffuseDrag = 0.25f;
		authored.mlDiffuseBallistic = 0;

		cXmlElement map("MapData", nullptr);
		FlexConfig::SaveMap(&map, authored);
		cFlexSettings loaded;
		Check(FlexConfig::LoadMap(&map, loaded) && loaded == authored, "Map lost FleX settings");

		// Invalid or missing attributes leave the caller's baseline intact.
		cXmlElement partial("MapData", nullptr);
		Check(!FlexConfig::LoadMap(&partial, loaded), "Missing FleX element overrode the profile");
		auto* flex = partial.CreateChildElement("FleX");
		Check(!FlexConfig::LoadMap(&partial, loaded), "Empty FleX element overrode the profile");
		flex->SetAttribute("Unknown", "1");
		Check(!FlexConfig::LoadMap(&partial, loaded), "Unknown FleX setting overrode the profile");
		flex->SetAttribute("Radius", "0.2m");
		flex->SetAttribute("MaxParticles", "0");
		flex->SetAttribute("ScatteringColor", "1 2 0");
		flex->SetAttribute("MaxDiffuseParticles", "0");
		flex->SetAttribute("DiffuseBallistic", "2.5");
		flex->SetAttribute("DiffuseLifetime", "0");
		flex->SetAttribute("DiffuseOpacity", "1.2");
		flex->SetAttribute("DiffuseScale", "-1");
		Check(!FlexConfig::LoadMap(&partial, loaded) && loaded == authored, "Invalid FleX settings overrode the profile");
		flex->SetAttribute("ParticleFriction", "auto");
		Check(FlexConfig::LoadMap(&partial, loaded) && loaded.mbAutoParticleFriction &&
			loaded.GetParticleFriction() == 0.1f * authored.mfDynamicFriction && loaded.HasSameAllocation(authored) &&
			loaded.mvScatteringColor == authored.mvScatteringColor, "Partial map changed unrelated values");

		flex->SetAttribute("MaxDiffuseParticles", "50000");
		Check(FlexConfig::LoadMap(&partial, loaded) && loaded.mlMaxDiffuseParticles == 50176,
			"Unaligned map diffuse limit was not rounded up");
		FlexConfig::SaveMap(&partial, loaded);
		Check(flex->GetAttributeString("MaxDiffuseParticles") == "50176", "Map lost aligned diffuse capacity");
	}

	void CheckMapSession()
	{
		cLowLevelPhysicsNewton backend;
		cPhysics physics(&backend);
		cFlexSettings profile, authored;
		profile.mfRadius = 0.2f;
		authored.mlMaxParticles = 1024;
		physics.SetFlexSettings(profile);
		auto* legacy = physics.CreateWorld(false);
		auto* map = physics.CreateWorld(false);
		physics.InitMapFlexSettings(map, L"one/pool.map", authored);
		Check(map->GetFlexSettings() == authored && legacy->GetFlexSettings() == profile,
			"Map settings leaked across worlds");
		Check(map->EmitFlexFluid(0, 0, 1), "Could not lock authored allocation");

		cFlexSettings edit = authored;
		edit.mfGravity = -4;
		edit.mlMaxParticles = 2048;
		edit.mlMaxDiffuseParticles = 8192;
		edit.mfDiffuseLifetime = 0.5f;
		edit.mbDiffuseParticles = !authored.mbDiffuseParticles;
		physics.SetFlexSettings(edit, map);
		const auto stats = map->GetFlexParticleStats();
		Check(stats.mlParticles == 1 && stats.mlMaxParticles == authored.mlMaxParticles &&
			stats.mlMaxDiffuseParticles == authored.mlMaxDiffuseParticles, "Stats used pending map limits");
		Check(map->GetFlexSettings().mfGravity == -4 && map->GetFlexSettings().HasSameAllocation(authored) &&
			map->GetFlexSettings().mlMaxDiffuseParticles == authored.mlMaxDiffuseParticles &&
			map->GetFlexSettings().mfDiffuseLifetime == edit.mfDiffuseLifetime &&
			map->GetFlexSettings().mbDiffuseParticles == edit.mbDiffuseParticles &&
			physics.GetFlexSettings(map) == edit && physics.GetFlexSettings() == profile,
			"Live or pending map settings were applied to the wrong scope");
		profile.mfGravity = -2;
		physics.SetFlexSettings(profile);
		Check(legacy->GetFlexSettings() == profile && map->GetFlexSettings().mfGravity == -4,
			"Profile edits overwrote an authored map");
		physics.DestroyWorld(map);
		auto* other = physics.CreateWorld(false);
		physics.InitMapFlexSettings(other, L"two/pool.map", authored);
		auto* reload = physics.CreateWorld(false);
		physics.InitMapFlexSettings(reload, L"one/pool.cmap", authored);
		Check(other->GetFlexSettings() == authored && reload->GetFlexSettings() == edit &&
			physics.CreateWorld(false)->GetFlexSettings() == profile, "Map reload lost session isolation");
	}

	void CheckCapacity(cPhysicsWorldNewton& world)
	{
		const cFlexSettings defaults = world.GetFlexSettings();
		Check(defaults.mlMaxParticles == 100000, "Unexpected default particle budget");
		auto settings = defaults;
		for(int invalid : {0, -1, (std::numeric_limits<int>::max)()})
		{
			settings.mlMaxParticles = invalid;
			Check(!world.SetFlexSettings(settings), "Invalid capacity accepted");
		}
		settings.mlMaxParticles = 1001;
		Check(world.SetFlexSettings(settings), "Could not reduce capacity");
		Check(world.EmitFlexFluid(cVector3f(0, 3, 0), 0, 10), "Could not emit into reduced solver");
		Check(!world.SetFlexSettings(defaults), "Changed capacity under a live solver");
		Check(world.EmitFlexFluid(cVector3f(0, 4, 0), 0, 1) && !world.EmitFlexFluid(0, 0, 1),
			"Reduced solver did not enforce the exact budget");
		Step(world, 2, 1001);
		world.ClearFlexParticles();

		settings.mlMaxParticles = 27000;
		Check(world.SetFlexSettings(settings), "Could not increase capacity");
		Check(world.EmitFlexFluid(cVector3f(0, 3, 0), 0, 30) && !world.EmitFlexFluid(0, 0, 1),
			"Larger solver did not enforce the exact budget");
		Step(world, 2, 27000);
		world.ClearFlexParticles();
		Check(world.SetFlexSettings(defaults), "Could not restore world defaults");
	}

	void CheckPhysics(cPhysicsWorldNewton& world)
	{
		const auto defaults = world.GetFlexSettings();
		const auto gravity = world.GetGravity();
		Check(defaults.mfStaticFriction == 0 && defaults.mfDynamicFriction == 0.1f &&
			defaults.mbAutoParticleFriction && std::abs(defaults.GetParticleFriction() - 0.01f) < 1e-6f,
			"Unexpected default FleX friction");
		Check(defaults.mlIterations == 4 && defaults.mlSubsteps == 3 && defaults.mfTimeScale == 1 &&
			defaults.mbPlayerCollision && defaults.mfGravity == -9.81f && world.GetFlexGravity() == gravity,
			"Unexpected default solver settings");
		auto settings = defaults;
		settings.mfDynamicFriction = 0.4f;
		settings.mfParticleFriction = 0;
		Check(std::abs(settings.GetParticleFriction() - 0.04f) < 1e-6f, "Automatic particle friction did not track dynamic friction");
		settings.mbAutoParticleFriction = false;
		Check(settings.GetParticleFriction() == 0 && settings.IsValid(), "Explicit zero particle friction ignored");

		settings.mlIterations = 0;
		Check(!world.SetFlexSettings(settings), "Zero iterations accepted");
		settings.mlIterations = 2;
		settings.mlSubsteps = cFlexSettings::MaxSubsteps + 1;
		Check(!world.SetFlexSettings(settings), "Excess substeps accepted");
		settings.mlSubsteps = 2;
		settings.mfTimeScale = cFlexSettings::MinTimeScale * 0.5f;
		Check(!world.SetFlexSettings(settings), "Unsafe nonzero time scale accepted");

		settings.mfTimeScale = 0;
		settings.mlMaxParticles = 1000;
		settings.mfRadius = 0.2f;
		settings.mfRestDistanceRatio = 0.6f;
		settings.mfCollisionDistanceRatio = 0.75f;
		Check(world.SetFlexSettings(settings), "Custom solver settings rejected");
		Check(world.EmitFlexFluid(cVector3f(-3, 3, 0), 0, 2), "Could not emit custom fluid lattice");
		Step(world, 3, 8);
		const auto& lattice = world.GetFlexParticles();
		Check(std::abs(lattice[1].x - lattice[0].x - 0.12f) < 1e-5f, "Fluid spacing ignored radius or rest distance");
		for(auto field : {&cFlexSettings::mfRadius, &cFlexSettings::mfRestDistanceRatio, &cFlexSettings::mfCollisionDistanceRatio})
		{
			auto changed = settings;
			changed.*field = defaults.*field;
			Check(changed.IsValid() && !world.SetFlexSettings(changed), "Changed particle distances under a live solver");
		}

		// A probe travelling at 2 m/s should advance 20 cm in twelve half-speed ticks.
		settings.mfTimeScale = 0.5f;
		settings.mfGravity = 0;
		Check(world.SetFlexSettings(settings) && world.GetFlexGravity() == cVector3f(0) && world.GetGravity() == gravity,
			"Zero FleX gravity should leave Newton gravity alone");
		settings.mfGravity = 8;
		Check(world.SetFlexSettings(settings) && world.GetGravity() == gravity, "FleX gravity affected Newton");
		Check(world.EmitFlexFluid(cVector3f(0, 3, 0), cVector3f(2, 0, 0), 1), "Could not emit time scale probe");
		Step(world, 12, 9);
		const auto probe = world.GetFlexParticles().back();
		Check(std::abs(probe.x - 0.2f) < 0.01f && std::abs(probe.y - 3.04f) < 0.01f,
			"Time scale or custom gravity did not reach the solver");
		settings.mfTimeScale = 0;
		Check(world.SetFlexSettings(settings), "Could not pause FleX");
		Step(world, 6, 9);
		Check(world.GetFlexParticles().back() == probe, "FleX advanced while paused");
		settings.mfTimeScale = 1;
		settings.mfGravity = defaults.mfGravity;
		Check(world.SetFlexSettings(settings), "Could not resume FleX");
		Step(world, 60, 9);
		Check(std::abs(world.GetFlexParticles().back().y - 1.09f) < 0.01f,
			"Resumed particle missed the custom contact distance");
		world.ClearFlexParticles();
		Check(world.SetFlexSettings(defaults), "Could not restore solver defaults");
	}

	void CheckSurfaceSamples(const std::vector<cFlexSurfaceParticle>& surface, const std::vector<cVector3f>& raw,
		bool smoothing, bool anisotropy)
	{
		Check(!raw.empty() && surface.size() == raw.size(), "Surface omitted fluid or included rigid particles");
		bool displaced = false, stretched = false;
		for(size_t i = 0; i < raw.size(); ++i)
		{
			const float shift = (surface[i].mvPosition - raw[i]).Length();
			Check(shift < 0.15f, "Nonfinite or unrelated smoothed position");
			if(!smoothing) Check(shift == 0, "Disabled smoothing moved a particle");
			if(shift > 0.001f) displaced = true;
			const auto& axes = surface[i].mvAxes;
			for(int j = 0; j < 3; ++j)
			{
				const float radius = axes[j].Length();
				Check(radius > 0.01f && radius < 0.11f, "Invalid fluid semi-axis length");
				if(std::abs(radius - axes[0].Length()) > 0.001f) stretched = true;
				for(int k = 0; k < j; ++k)
					Check(std::abs(cMath::Vector3Dot(axes[j], axes[k])) < 0.002f * radius * axes[k].Length(),
						"Non-orthogonal fluid axes");
			}
		}
		Check(displaced == smoothing, "Unexpected native smoothing result");
		Check(stretched == anisotropy, "Unexpected native anisotropy result");
	}

	void CheckSurface(cPhysicsWorldNewton& world)
	{
		const auto defaults = world.GetFlexSettings();
		Check(defaults.mbSurfaceRendering && defaults.mbScreenSpaceReflections && defaults.mbCaustics &&
			defaults.mfSmoothing > 0 && defaults.mfAnisotropyScale > 0, "Surface outputs disabled by default");
		Check(defaults.mbGGX && defaults.mfSurfaceRoughness == 0.18f, "Unexpected water shading defaults");
		Check(defaults.mfTurbidity == 0 && defaults.mvScatteringColor == cVector3f(0.35f, 0.32f, 0.24f),
			"Unexpected water turbidity defaults");
		for(float invalid : {-1.0f, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()})
		{
			auto settings = defaults;
			settings.mfSurfaceRoughness = invalid;
			Check(!world.SetFlexSettings(settings), "Invalid surface roughness accepted");
			settings = defaults;
			settings.mfTurbidity = invalid;
			Check(!world.SetFlexSettings(settings), "Invalid turbidity accepted");
			for(int i = 0; i < 3; ++i)
			{
				settings = defaults;
				settings.mvScatteringColor.v[i] = invalid;
				Check(!world.SetFlexSettings(settings), "Invalid scattering color accepted");
			}
			settings = defaults;
			settings.mfSmoothing = invalid;
			Check(!world.SetFlexSettings(settings), "Invalid smoothing accepted");
			settings = defaults;
			settings.mfAnisotropyScale = invalid;
			Check(!world.SetFlexSettings(settings), "Invalid anisotropy accepted");
		}
		auto settings = defaults;
		settings.mfSmoothing = 1.1f;
		Check(!world.SetFlexSettings(settings), "Excess smoothing accepted");
		settings = defaults;
		settings.mfSurfaceRoughness = 1.1f;
		Check(!world.SetFlexSettings(settings), "Excess surface roughness accepted");
		settings = defaults;
		settings.mvScatteringColor.y = 1.1f;
		Check(!world.SetFlexSettings(settings), "Excess scattering color accepted");
		Check(world.GetFlexSurfaceParticles().empty(), "Surface before emission");
		Check(world.EmitFlexFluid(cVector3f(0, 4, 0), 0, 10), "Could not emit surface test block");
		CheckSurfaceSamples(world.GetFlexSurfaceParticles(), world.GetFlexParticles(), false, false);

		// Append between the solver update and the first readback. The new
		// particle has no GPU smoothing or axes until the next update.
		world.Update(1.0f / 60);
		const cVector3f extra(3, 4, 0);
		Check(world.EmitFlexFluid(extra, 0, 1), "Could not append a surface particle");
		const auto& surface = world.GetFlexSurfaceParticles();
		Check(surface.size() == 1001 && surface.back().mvPosition == extra, "Missing unsolved surface particle");
		CheckSurfaceSamples(surface, world.GetFlexParticles(), true, true);
		CheckSurfaceSamples(world.GetFlexSurfaceParticles(), world.GetFlexParticles(), true, true);

		// Change visualization while the same solver is live. Read raw data
		// first, as the game does when deciding whether to draw the fluid.
		settings = defaults;
		settings.mbScreenSpaceReflections = false;
		for(int mask = 0; mask < 4; ++mask)
		{
			settings.mbCaustics = (mask & 1) != 0;
			settings.mbGGX = (mask & 2) != 0;
			settings.mfSurfaceRoughness = (mask & 1) ? 1.0f : 0.0f;
			settings.mfTurbidity = (mask & 2) ? 0.5f : 4.0f;
			settings.mvScatteringColor = cVector3f(0.0f, 0.25f, 1.0f);
			settings.mfSmoothing = (mask & 1) ? 0.75f : 0;
			settings.mfAnisotropyScale = (mask & 2) ? defaults.mfAnisotropyScale : 0;
			Check(world.SetFlexSettings(settings), "Could not change fluid render outputs");
			Check(world.GetFlexSettings().mbCaustics == settings.mbCaustics &&
				!world.GetFlexSettings().mbScreenSpaceReflections, "Caustics and SSR settings must be independent");
			Check(world.GetFlexSettings().mbGGX == settings.mbGGX &&
				world.GetFlexSettings().mfSurfaceRoughness == settings.mfSurfaceRoughness,
				"Water shading settings did not reach the live world");
			Check(world.GetFlexSettings().mfTurbidity == settings.mfTurbidity &&
				world.GetFlexSettings().mvScatteringColor == settings.mvScatteringColor,
				"Water turbidity settings did not reach the live world");
			Step(world, 1, 1001);
			CheckSurfaceSamples(world.GetFlexSurfaceParticles(), world.GetFlexParticles(),
				settings.mfSmoothing > 0, settings.mfAnisotropyScale > 0);
		}
		settings.mbSurfaceRendering = false;
		Check(world.SetFlexSettings(settings), "Could not switch to debug spheres");
		Step(world, 1, 1001);
		Check(world.GetFlexSurfaceParticles().empty(), "Disabled surface retained particles");
		Check(world.SetFlexSettings(defaults), "Could not restore surface settings");
		Step(world, 1, 1001);
		CheckSurfaceSamples(world.GetFlexSurfaceParticles(), world.GetFlexParticles(), true, true);
		world.ClearFlexParticles();
		Check(world.GetFlexSurfaceParticles().empty(), "Stale surface after clear");
	}

	void CheckDiffuse(cPhysicsWorldNewton& world)
	{
		const auto defaults = world.GetFlexSettings();
		auto settings = defaults;
		for(int invalid : {0, -1, cFlexSettings::DiffuseParticleLimit + 1, INT_MAX})
		{
			settings.mlMaxDiffuseParticles = invalid;
			Check(!world.SetFlexSettings(settings), "Invalid diffuse capacity accepted");
		}
		Check(cFlexSettings::RoundDiffuseCapacity(1) == 256 && cFlexSettings::RoundDiffuseCapacity(256) == 256 &&
			cFlexSettings::RoundDiffuseCapacity(257) == 512 &&
			cFlexSettings::RoundDiffuseCapacity(cFlexSettings::DiffuseParticleLimit) == cFlexSettings::DiffuseParticleLimit,
			"Incorrect diffuse block rounding");
		settings.mlMaxParticles = 1000;
		settings.mlMaxDiffuseParticles = 512;
		settings.mbDiffuseParticles = true;
		settings.mfDiffuseLifetime = 0.5f;
		settings.mfDiffuseThreshold = 1000;
		Check(world.SetFlexSettings(settings) && world.GetFlexDiffuseParticles().empty(), "Unexpected initial spray");

		// Fill every primary slot. A splash must still produce passive samples
		// without replacing any fluid or depending on the water surface pass.
		auto splash = [&]() {
			Check(world.EmitFlexFluid(cVector3f(0,2.4f,0), cVector3f(0,-6,0), 10), "Could not seed splash");
			Step(world, 20, 1000);
			const auto& spray = world.GetFlexDiffuseParticles();
			Check(!spray.empty() && spray.size() <= settings.mlMaxDiffuseParticles, "Missing or excessive spray");
			std::printf("Diffuse: %zu of %d slots, %zu fluid particles\n", spray.size(),
				settings.mlMaxDiffuseParticles, world.GetFlexParticles().size());
			for(const auto& p : spray)
				Check(p.mfLife > 0 && p.mfLife <= 1 && std::isfinite(p.mvPosition.SqrLength()) &&
					std::isfinite(p.mvVelocity.SqrLength()), "Invalid diffuse sample");
			const auto* data = spray.data();
			Check(world.GetFlexDiffuseParticles().data() == data, "Repeated query lost diffuse samples");
		};
		splash();
		auto resize = settings;
		resize.mlMaxDiffuseParticles *= 2;
		Check(!world.SetFlexSettings(resize), "Resized a live diffuse pool");
		settings.mfDiffuseThreshold = 0;
		Check(world.SetFlexSettings(settings) && !world.GetFlexDiffuseParticles().empty(), "Threshold cleared active spray");
		Step(world, 35, 1000);
		Check(world.GetFlexDiffuseParticles().empty(), "Spray failed to expire after stopping emission");
		world.ClearFlexParticles();

		settings.mbSurfaceRendering = false;
		settings.mfDiffuseThreshold = 1000;
		Check(world.SetFlexSettings(settings), "Could not enable spray without a surface");
		splash();
		settings.mbDiffuseParticles = false;
		Check(world.SetFlexSettings(settings) && world.GetFlexDiffuseParticles().empty() &&
			world.GetFlexParticleStats().mlDiffuseParticles == 0, "Stale spray on live disable");
		Step(world, 1, 1000);
		settings.mbDiffuseParticles = true;
		settings.mfDiffuseThreshold = 0;
		Check(world.SetFlexSettings(settings), "Could not resume diffuse simulation");
		Step(world, 1, 1000);
		Check(world.GetFlexDiffuseParticles().empty(), "Disabled spray reappeared");
		world.ClearFlexParticles();

		// The UI, readback and renderer must all use the full aligned capacity.
		settings = defaults;
		settings.mlMaxDiffuseParticles = 50000;
		settings.mfDiffuseThreshold = 1;
		Check(world.SetFlexSettings(settings), "Could not change diffuse capacity after clear");
		const int capacity = world.GetFlexSettings().mlMaxDiffuseParticles;
		Check(capacity == 50176 && world.GetFlexParticleStats().mlMaxDiffuseParticles == capacity,
			"Unallocated world did not report the aligned capacity");
		Check(world.EmitFlexFluid(cVector3f(0,3,0), cVector3f(0,-6,0), 26), "Could not seed large splash");
		size_t peak = 0;
		for(int tick = 0; tick < 120; ++tick)
		{
			Step(world, 1, 26 * 26 * 26);
			const auto stats = world.GetFlexParticleStats();
			const auto& spray = world.GetFlexDiffuseParticles();
			Check(stats.mlMaxDiffuseParticles == capacity && stats.mlDiffuseParticles >= spray.size() &&
				stats.mlDiffuseParticles <= capacity && world.GetFlexParticleStats().mlDiffuseParticles == stats.mlDiffuseParticles,
				"Stats disagree with diffuse pool usage");
			peak = (std::max)(peak, spray.size());
			for(const auto& p : spray)
				Check(std::isfinite(p.mvPosition.SqrLength()) && std::isfinite(p.mvVelocity.SqrLength()),
					"Corrupt diffuse sample at capacity");
		}
		std::printf("Diffuse limit: %zu of %d slots\n", peak, capacity);
		Check(peak == capacity, "Rounded diffuse slots were not usable");
		world.ClearFlexParticles();
		Check(!world.GetFlexParticleStats().mlParticles && !world.GetFlexParticleStats().mlDiffuseParticles,
			"Particle stats survived a clear");
		Check(world.SetFlexSettings(defaults), "Could not restore diffuse settings");
		Check(world.EmitFlexFluid(cVector3f(0,3,0), 0, 1), "Could not restart after a saturated diffuse pool");
		Step(world, 2, 1);
		Check(world.GetFlexParticles()[0].y < 3, "Fluid stopped moving after diffuse pool resize");
		world.ClearFlexParticles();
	}

	void CheckAreas(cPhysicsWorldNewton& world)
	{
		const auto defaults = world.GetFlexSettings();
		auto settings = defaults;
		settings.mlMaxParticles = 8;
		// Exercise the maximum rest distance, where an unguarded FleX
		// neighbor radius can produce nonfinite particles on a lattice.
		settings.mfRadius = 0.125f;
		settings.mfRestDistanceRatio = 1;
		settings.mfGravity = settings.mfCohesion = settings.mfViscosity = 0;
		Check(world.SetFlexSettings(settings), "Could not set area test parameters");
		const float s = settings.GetSpacing();

		cFlexArea source;
		source.mvSize = cVector3f(2*s);
		source.mtxTransform = cMath::MatrixRotateY(kPi2f);
		source.mtxTransform.SetTranslation(cVector3f(0, 4, 0));
		source.mfInitialVelocity = 3.75f;
		const cFlexGrid volume(source, s);
		Check(volume.GetCount() == 8 && volume.GetLocalPosition(0, 0, 0) == cVector3f(-0.5f*s) &&
			volume.GetLocalPosition(1, 1, 1) == cVector3f(0.5f*s), "Geometry grid not centered");
		cFlexArea invalid = source;
		invalid.mvSize.y = 0;
		Check(!world.SetFlexArea(1, invalid) && !cFlexGrid(invalid, s).GetCount(), "Accepted an empty area");
		invalid = source;
		invalid.mfInitialVelocity = -1;
		Check(!world.SetFlexArea(1, invalid), "Accepted negative speed");

		Check(world.SetFlexArea(1, source) && world.HasFlexSolver(), "Geometry failed to prewarm");
		Step(world, 1, 8);
		const auto& particles = world.GetFlexParticles();
		Check(std::abs(particles[0].x) < 0.005f && std::abs(particles[0].z - 0.5f*s) < 0.005f,
			"Geometry failed to rotate samples and initial velocity");
		world.ClearFlexParticles();
		Check(world.SetFlexArea(1, source) && !world.HasFlexSolver(), "Cleared Geometry rearmed the solver");
		Step(world, 2, 0);
		world.RemoveFlexArea(1);
		Check(world.SetFlexArea(1, source), "Could not reactivate Geometry");
		Step(world, 1, 8);
		world.RemoveFlexArea(1);
		world.ClearFlexParticles();

		cFlexArea drain;
		drain.mBehavior = eFlexFlowBehavior_Outflow;
		drain.mvSize = cVector3f(1, 1, 0.01f);
		drain.mtxTransform = cMath::MatrixRotateY(kPi2f);
		drain.mtxTransform.SetTranslation(cVector3f(0.1f, 4, 0));
		Check(world.SetFlexArea(2, drain) && !world.HasFlexSolver(), "Drain alone allocated a solver");
		Check(world.EmitFlexFluid(cVector3f(0, 4, 0), cVector3f(12, 0, 0), 1) &&
			world.EmitFlexFluid(cVector3f(2, 4, 0), cVector3f(1, 0, 0), 1), "Could not emit drain probes");
		Step(world, 1, 2);
		Check(world.GetFlexSurfaceParticles().size() == 2, "Missing pre-drain surface");
		Step(world, 1, 1);
		Check(std::abs(world.GetFlexParticles()[0].x - (2 + 2.0f/60)) < 0.003f &&
			world.GetFlexSurfaceParticles().size() == 1, "Compaction lost survivor velocity or surface");
		drain.mvSize = cVector3f(8);
		Check(world.SetFlexArea(2, drain), "Could not resize drain");
		Step(world, 1, 0);
		Check(world.GetFlexSurfaceParticles().empty(), "Stale drained surface");
		world.RemoveFlexArea(2);
		world.ClearFlexParticles();

		// Toggling or moving a drain between ticks must not rewrite the
		// previous tick's crossing, even when the last area is removed.
		drain.mvSize = cVector3f(1, 1, 0.01f);
		Check(world.SetFlexArea(2, drain) && world.EmitFlexFluid(cVector3f(0, 4, 0), cVector3f(12, 0, 0), 1),
			"Could not set up switched drain");
		Step(world, 1, 1);
		world.RemoveFlexArea(2);
		Step(world, 1, 0);

		drain.mtxTransform.SetTranslation(cVector3f(2, 4, 0));
		Check(world.SetFlexArea(2, drain) && world.EmitFlexFluid(cVector3f(0, 4, 0), cVector3f(12, 0, 0), 1),
			"Could not set up moving drain");
		Step(world, 1, 1);
		drain.mtxTransform.SetTranslation(cVector3f(0.1f, 4, 0));
		Check(world.SetFlexArea(2, drain), "Could not move drain behind particle");
		Step(world, 1, 1);
		drain.mtxTransform.SetTranslation(world.GetFlexParticles().front());
		Check(world.SetFlexArea(2, drain), "Could not move drain onto particle");
		Step(world, 1, 0);
		world.RemoveFlexArea(2);
		world.ClearFlexParticles();

		// Moving a Newton collider while the drained solver is idle must
		// give the same contact as leaving it at the final pose throughout.
		auto contactAfterDrain = [&](float startY)
		{
			auto* box = world.CreateBody("Idle box", world.CreateBoxShape(cVector3f(1, 0.5f, 1), nullptr));
			box->SetMass(1);
			box->SetGravity(false);
			box->SetPosition(cVector3f(0, startY, 0));
			Check(world.EmitFlexFluid(cVector3f(3, 4, 0), 0, 1), "Could not prime idle solver");
			Step(world, 1, 1);
			drain.mvSize = cVector3f(8);
			Check(world.SetFlexArea(2, drain), "Could not empty solver");
			Step(world, 1, 0);
			world.RemoveFlexArea(2);
			box->SetPosition(cVector3f(0, 3, 0));
			Step(world, 3, 0);
			Check(world.EmitFlexFluid(cVector3f(0, 3.25f + 0.5f * settings.GetCollisionDistance(), 0), 0, 1),
				"Could not restart idle solver");
			Step(world, 1, 1);
			const float y = world.GetFlexParticles().front().y;
			world.DestroyBody(box);
			world.ClearFlexParticles();
			return y;
		};
		const float stationary = contactAfterDrain(3);
		Check(std::abs(contactAfterDrain(2) - stationary) < 0.001f, "Stale Newton motion after draining");

		source.mBehavior = eFlexFlowBehavior_Inflow;
		source.mvSize.y = s;
		const cFlexGrid nozzle(source, s);
		Check(nozzle.GetCount() == 2 && nozzle.GetRate(source.mfInitialVelocity) == 60 &&
			nozzle.GetLocalPosition(0, 0, 0).z == s, "Wrong inflow rate or face");
		Check(world.SetFlexArea(1, source), "Could not register inflow");
		settings.mfTimeScale = 0;
		Check(world.SetFlexSettings(settings), "Could not pause");
		Step(world, 5, 0);
		settings.mfTimeScale = 0.5f;
		Check(world.SetFlexSettings(settings), "Could not resume");
		Step(world, 3, 0);
		Step(world, 1, 2);
		Check(world.GetFlexParticles()[0].x > s, "Inflow did not exit local +Z face");
		Step(world, 20, 8);
		Check(world.SetFlexArea(2, drain), "Could not re-enable drain");
		Step(world, 4, 0);
		world.RemoveFlexArea(2);
		Step(world, 3, 0);
		Step(world, 1, 2);
		world.ClearFlexParticles();
		Step(world, 4, 2);
		// Occupied cells don't accept overlapping drops, even if the
		// other cells of that same layer have room.
		world.ClearFlexParticles();
		const auto blocker = cMath::MatrixMul(source.mtxTransform, nozzle.GetLocalPosition(0, 0, 0));
		Check(world.EmitFlexFluid(blocker, 0, 1), "Could not block one inflow cell");
		Step(world, 4, 2);
		world.ClearFlexParticles();

		settings.mfTimeScale = 1;
		source.mfInitialVelocity = 15;
		Check(world.SetFlexSettings(settings) && world.SetFlexArea(1, source), "Could not set fast inflow");
		Step(world, 1, 4);
		Check(std::abs(world.GetFlexParticles()[2].x - world.GetFlexParticles()[0].x - s) < 0.003f,
			"Multiple layers in one tick lost their separation");
		world.RemoveFlexArea(1);
		Step(world, 4, 4);
		world.ClearFlexParticles();
		Check(world.SetFlexSettings(defaults), "Could not restore area settings");
	}

	void CheckFluidTools(cPhysicsWorldNewton& world)
	{
		const auto defaults = world.GetFlexSettings();
		auto settings = defaults;
		settings.mlMaxParticles = 158; // Three circular layers plus two spare slots.
		settings.mfRadius = 0.125f;
		settings.mfRestDistanceRatio = 1;
		settings.mfGravity = settings.mfCohesion = settings.mfViscosity = 0;
		Check(world.SetFlexSettings(settings), "Could not configure fluid tools");
		const cVector3f center(0, 4, 0), forward(1, 0, 0);
		cMatrixf nozzle = cMath::MatrixRotateY(kPi2f);
		nozzle.SetTranslation(center);
		Check(!world.QueueFlexStream(nozzle, 0) && !world.QueueFlexStream(nozzle, 16) &&
			!world.HasFlexSolver(), "Invalid stream speed allocated a solver");
		// At half a layer per tick a tap still fires. Only consecutive requests
		// accumulate distance, and a stopped stream cannot emit on its own.
		for(int i = 0; i < 3; ++i)
		{
			Check(world.QueueFlexStream(nozzle, 3.75f), "Stream request failed");
			Step(world, 1, i == 2 ? 104 : 52);
		}
		Step(world, 2, 104);
		Check(std::abs(world.GetFlexParticles().front().x - 0.3125f) < 0.005f,
			"Stream did not travel along the nozzle axis at the requested speed");
		Check(world.QueueFlexStream(nozzle, 15), "Fast stream request failed");
		Step(world, 1, 156);
		Check(world.QueueFlexStream(nozzle, 15), "Full stream request failed");
		Step(world, 1, 156);
		world.ClearFlexParticles();

		// A queued shot cannot survive a pause. At half time the fastest
		// stream produces just one layer at this spacing.
		Check(world.QueueFlexStream(nozzle, 15), "Could not queue stream before pause");
		settings.mfTimeScale = 0;
		Check(world.SetFlexSettings(settings), "Could not pause stream");
		Step(world, 1, 0);
		settings.mfTimeScale = 0.5f;
		Check(world.SetFlexSettings(settings), "Could not resume stream");
		Step(world, 1, 0);
		Check(world.QueueFlexStream(nozzle, 15), "Could not queue half-time stream");
		Step(world, 1, 52);
		world.ClearFlexParticles();
		settings.mfTimeScale = 1;
		Check(world.SetFlexSettings(settings), "Could not restore normal speed");

		// Drain slot zero while the held pair occupies the tail. The moved
		// particle must stay held and a new particle in its old slot must not.
		const cVector3f spare(3, 4, 0), other(-3, 4, 0);
		Check(world.EmitFlexFluid(other, 0, 1) && world.EmitFlexFluid(spare, 0, 1) &&
			world.EmitFlexFluid(center, 0, 1) && world.EmitFlexFluid(center + cVector3f(0, 0.15f, 0), 0, 1),
			"Could not seed fluid grab probes");
		float depth = 0.9f;
		Check(!world.BeginFlexFluidGrab(center - forward, forward, depth), "Grab reached past an occluder");
		depth = 2;
		Check(world.BeginFlexFluidGrab(center - forward, forward, depth) && std::abs(depth - 1) < 0.001f,
			"Grab missed the nearest fluid");
		cFlexArea drain;
		drain.mBehavior = eFlexFlowBehavior_Outflow;
		drain.mtxTransform.SetTranslation(other);
		Check(world.SetFlexArea(9, drain) && world.MoveFlexFluidGrab(center + forward), "Could not move fluid");
		Step(world, 1, 3);
		world.RemoveFlexArea(9);
		Check(world.EmitFlexFluid(other, 0, 1), "Could not reuse the old held slot");
		Step(world, 14, 4);
		const auto& p = world.GetFlexParticles();
		Check((p[2] - center - forward).Length() < 0.02f &&
			std::abs((p[0] - p[2]).Length() - settings.GetSpacing()) < 0.01f && p[1] == spare && p[3] == other,
			"Grab lost its center, spacing or particle identity during compaction");
		const auto beforeThrow = p[0];
		world.ReleaseFlexFluidGrab(forward * 10);
		Step(world, 3, 4);
		Check((p[0] - beforeThrow - forward * 0.5f).Length() < 0.02f && std::abs(p[2].x - 1.5f) < 0.02f &&
			p[1] == spare && p[3] == other && !world.MoveFlexFluidGrab(center), "Fluid throw failed");

		depth = 2;
		Check(world.BeginFlexFluidGrab(center, forward, depth), "Could not grab thrown fluid");
		Step(world, 4, 4);
		drain.mtxTransform.SetTranslation(p[2]);
		Check(world.SetFlexArea(9, drain), "Could not drain held fluid");
		Step(world, 1, 2);
		Check(!world.MoveFlexFluidGrab(center), "Empty selection remained held after outflow");
		world.RemoveFlexArea(9);
		world.ClearFlexParticles();
		Check(world.SetFlexSettings(defaults), "Could not restore fluid tool settings");
	}

	void CheckFluidBall(cPhysicsWorldNewton& world)
	{
		const auto defaults = world.GetFlexSettings();
		auto settings = defaults;
		settings.mlMaxParticles = 128;
		settings.mfRadius = 0.125f;
		settings.mfRestDistanceRatio = 0.8f;
		settings.mfGravity = settings.mfCohesion = settings.mfViscosity = 0;
		Check(world.SetFlexSettings(settings), "Could not configure fluid ball");
		const cVector3f center(0, 4, 0), up(0, 1, 0), side(0.4f, 0, 0);
		auto grab = [&]() {
			float depth = 2;
			Check(world.BeginFlexFluidGrab(center + up, up * -1.0f, depth), "Could not grab seed");
		};

		// A lone seed can gather later arrivals, but only with a clear path.
		auto* wall = world.CreateBody("Divider", world.CreateBoxShape(cVector3f(0.05f, 1, 1), nullptr));
		wall->SetPosition(center + side * 0.5f);
		Check(world.EmitFlexFluid(center, 0, 1), "Could not seed ball");
		grab();
		Step(world, 15, 1);
		Check(world.EmitFlexFluid(center + side, 0, 1), "Could not add late arrival");
		Step(world, 20, 2);
		const auto& pair = world.GetFlexParticles();
		Check((pair[1] - center - side).Length() < 0.005f, "Grab pulled water through wall");
		world.DestroyBody(wall);
		Step(world, 20, 2);
		Check(std::abs((pair[1] - center).Length() - settings.GetSpacing()) < 0.01f,
			"Grab did not gather newly accessible fluid");

		cFlexArea drain;
		drain.mBehavior = eFlexFlowBehavior_Outflow;
		drain.mvSize = cVector3f(0.06f);
		drain.mtxTransform.SetTranslation(center);
		Check(world.SetFlexArea(9, drain), "Could not drain only the seed");
		Step(world, 1, 1);
		world.RemoveFlexArea(9);
		Check(world.MoveFlexFluidGrab(center + up), "Losing the seed dropped the rest of the ball");
		Step(world, 20, 1);
		Check((pair[0] - center - up).Length() < 0.01f, "Survivor did not take the center");
		world.ClearFlexParticles();

		// A flat sheet should become a filled ball. At 10 cm spacing there
		// are two layers around the center, leaving the rest of the pool free.
		cFlexArea pool;
		pool.mvSize = cVector3f(9, 1, 9) * settings.GetSpacing();
		pool.mtxTransform.SetTranslation(center);
		Check(world.SetFlexArea(10, pool), "Could not seed a shallow pool");
		Step(world, 1, 81);
		world.RemoveFlexArea(10);
		grab();
		Step(world, 24, 81);
		const auto target = center + up;
		Check(world.MoveFlexFluidGrab(target), "Could not lift ball");
		Step(world, 20, 81);
		int gathered = 0;
		cVector3f extent(0);
		for(const auto& p : world.GetFlexParticles())
		{
			const auto offset = p - target;
			if(offset.Length() > 0.24f) continue;
			++gathered;
			for(int i = 0; i < 3; ++i)
				extent.v[i] = (std::max)(extent.v[i], std::abs(offset.v[i]));
		}
		std::printf("Fluid ball: %d of 81 particles, extents %.3f %.3f %.3f m\n", gathered, extent.x, extent.y, extent.z);
		Check(gathered == 61 && (extent - cVector3f(0.2f)).Length() < 0.03f, "Ball size or shape changed");
		Check(world.EmitFlexFluid(target + side, 0, 1), "Could not add full-ball probe");
		Step(world, 15, 82);
		Check((world.GetFlexParticles().back() - target - side).Length() < 0.005f,
			"Full ball kept gathering particles");
		world.ReleaseFlexFluidGrab();
		world.ClearFlexParticles();

		// At the default spacing a full ball has three layers. Throw it
		// straight up and verify that only those samples leave the sheet.
		settings.mlMaxParticles = 400;
		settings.mfRadius = 0.1f;
		settings.mfRestDistanceRatio = 0.65f;
		pool.mvSize = cVector3f(19, 1, 19) * settings.GetSpacing();
		Check(world.SetFlexSettings(settings) && world.SetFlexArea(10, pool), "Could not seed default pool");
		Step(world, 1, 361);
		world.RemoveFlexArea(10);
		grab();
		Step(world, 24, 361);
		Check(world.MoveFlexFluidGrab(target), "Could not lift full ball");
		Step(world, 24, 361);
		world.ReleaseFlexFluidGrab(up * 10);
		Step(world, 3, 361);
		int thrown = 0;
		for(const auto& p : world.GetFlexParticles())
			if((p - target - up * 0.5f).Length() < 0.24f) ++thrown;
		Check(thrown == 169, "Throw did not carry the full ball at default spacing");
		world.ClearFlexParticles();
		Check(world.SetFlexSettings(defaults), "Could not restore settings after ball test");
	}

	void CheckRigids(cPhysicsWorldNewton& world)
	{
		auto solver = iFlexWorld::Create(world.GetFlexSettings());
		Check(solver != nullptr, "No GPU solver");
		const float s = world.GetFlexSettings().GetSpacing();
		std::vector<cVector3f> samples;
		for(int x = 0; x < 6; ++x)
		for(int y = 0; y < 4; ++y)
		for(int z = 0; z < 8; ++z)
			samples.emplace_back((x + 1.5f)*s, (y + 0.5f)*s, (z - 2)*s);
		cMatrixf a = cMath::MatrixTranslate(cVector3f(-2, 4, -1));
		cMatrixf b = cMath::MatrixRotateY(0.7f);
		b.SetTranslation(cVector3f(2, 3, 1));
		const int first = solver->AddRigid(samples, a, 12, 1);
		const int second = solver->AddRigid(samples, b, 12, 1);
		Check(first && second && first != second, "Could not add two rigids");
		Check(solver->GetParticleStats().mlParticles == 384, "Stats did not count both rigid bodies");
		Check(!solver->AddRigid(samples, b, 0, 1), "Zero mass accepted");
		Check(!solver->AddRigid(samples, cMath::MatrixScale(2), 12, 1), "Scale in pose accepted");
		// 25^3 fits alone but exceeds capacity with the two 192-particle bodies.
		Check(!solver->Emit(0, 0, 25), "Ignored rigid particle budget");
		auto step = [&](int ticks)
		{
			while(ticks--) Check(solver->Update(world, 1.0f/60), "Rigid update failed");
		};
		cMatrixf pose;
		// The pivot is offset from the center of mass and the second box is rotated.
		cFlexRigidMotion motion;
		const cVector3f center = cMath::MatrixMul(b, cVector3f(4*s, 2*s, 1.5f*s));
		Check(solver->GetRigidMotion(second, motion) && std::abs(motion.mfMass - 12) < 0.001f &&
			cMath::Vector3Dist(motion.mtxTransform.GetTranslation(), center) < 0.001f &&
			std::abs(motion.mtxInertia.m[1][1] - 98*s*s) < 0.001f, "Invalid grab mass, center or inertia");
		const cVector3f spin(1, -2, 0.5f);
		Check(solver->SetRigidVelocity(second, cVector3f(-10, 0, 0), spin), "Could not throw rigid");
		// Check spin on the first solved pose. Shape matching damps rotation
		// about the long axis of this non-cubic particle cloud during flight.
		step(1);
		Check(solver->GetRigidMotion(second, motion) && cMath::Vector3Dist(motion.mvAngularVelocity, spin) < 0.3f,
			"Incorrect world-space spin after the first step");
		step(3);
		Check(solver->GetRigidMotion(second, motion) &&
			std::abs(motion.mtxTransform.GetTranslation().x - (center.x - 10.0f*4/60)) < 0.02f &&
			motion.mvLinearVelocity.y < -0.3f, "Thrown rigid lost its speed or gravity");
		Check(solver->GetRigidMotion(first, motion) && std::abs(motion.mvLinearVelocity.x) < 0.01f,
			"Throw affected another rigid");
		Check(solver->ResetRigid(second, b) && solver->GetRigidMotion(second, motion) &&
			motion.mvLinearVelocity.SqrLength() == 0 && motion.mvAngularVelocity.SqrLength() == 0,
			"Restoring a thrown rigid kept stale motion");
		step(12);
		Check(solver->GetParticles().empty() && solver->GetSurfaceParticles().empty(),
			"Rigid samples escaped into fluid renderer");
		Check(solver->GetRigidTransform(second, pose), "Missing second rigid");
		Check(std::abs(pose.m[0][2] - b.m[0][2]) < 0.005f &&
			std::abs(pose.GetTranslation().x - 2) < 0.005f &&
			std::abs(pose.GetTranslation().z - 1) < 0.005f, "Wrong rotation or pivot correction");
		float y = pose.GetTranslation().y;
		Check(y < 2.9f && y > 2.6f, "Gravity did not affect the rigid");
		solver->RemoveRigid(first);
		Check(!solver->GetRigidTransform(first, pose), "Removed handle is still valid");
		Check(!solver->GetRigidMotion(first, motion) && !solver->SetRigidVelocity(first, 0, 0),
			"Removed handle accepted a grab command");
		Check(solver->Emit(cVector3f(0, 5, 0), 0, 6), "Could not emit alongside rigids");
		step(1);
		Check(solver->GetParticles().size() == 216, "Mixed solver did not isolate the fluid prefix");
		Check(solver->GetParticleStats().mlParticles == 192 + 216, "Mixed solver stats lost rigid or fluid samples");
		CheckSurfaceSamples(solver->GetSurfaceParticles(), solver->GetParticles(), true, true);
		cFlexFlows flows;
		auto& drain = flows.areas[1].area;
		drain.mBehavior = eFlexFlowBehavior_Outflow;
		drain.mvSize = cVector3f(20);
		Check(solver->Update(world, 1.0f/60, &flows) && solver->GetParticles().empty() &&
			solver->GetRigidTransform(second, pose), "Outflow failed to isolate fluid from rigids");
		Check(solver->Emit(cVector3f(0, 5, 0), 0, 6), "Could not reuse drained slots");
		solver->ClearFluid();
		Check(solver->GetSurfaceParticles().empty(), "Cleared fluid survived alongside a rigid");
		step(1);
		Check(solver->GetParticles().empty() && solver->GetRigidTransform(second, pose)
			&& pose.GetTranslation().y < y - 0.04f, "Deletion or clear lost rigid momentum");
		step(90);
		Check(solver->GetRigidTransform(second, pose) && std::abs(pose.GetTranslation().y - 1) < 0.05f,
			"Rigid did not settle on the cached floor");
		// A single fluid particle should rest on the rigid, then fall when it is removed.
		const cVector3f probe = cMath::MatrixMul(pose, cVector3f(4*s, 0.7f, 0));
		Check(solver->Emit(probe, 0, 1), "Cannot emit after clearing");
		const auto& fresh = solver->GetSurfaceParticles();
		Check(fresh.size() == 1 && fresh[0].mvPosition == probe, "Re-emission reused stale surface data");
		step(60);
		Check(solver->GetParticles()[0].y > 1.20f, "Fluid failed to collide with rigid");
		solver->RemoveRigid(second);
		step(60);
		Check(!solver->HasRigids(), "Stale rigid after removing the last body");
		CheckContact("Removed rigid", solver->GetParticles()[0].y, 1);
		solver->ClearFluid();
		const int lower = solver->AddRigid(samples, a, 12, 1);
		const auto defaults = world.GetFlexSettings();
		// Repeat the same slide on the cached floor with the solver already running.
		auto slide = [&]()
		{
			Check(solver->ResetRigid(lower, cMath::MatrixTranslate(cVector3f(-2, 1, 0))), "Could not reset slide");
			step(15);
			Check(solver->GetRigidMotion(lower, motion), "Missing sliding rigid");
			const float start = motion.mtxTransform.GetTranslation().x;
			Check(solver->SetRigidVelocity(lower, cVector3f(1.5f, 0, 0), 0), "Could not start slide");
			step(60);
			Check(solver->GetRigidMotion(lower, motion), "Lost sliding rigid");
			return motion.mtxTransform.GetTranslation().x - start;
		};
		const float normal = slide();
		auto settings = defaults;
		settings.mfDynamicFriction = 0;
		Check(world.SetFlexSettings(settings), "Could not set zero dynamic friction");
		const float frictionless = slide();
		Check(world.SetFlexSettings(defaults), "Could not restore friction");
		std::printf("Slide in one second: default %.3f m, zero dynamic friction %.3f m\n", normal, frictionless);
		Check(normal > 0 && normal + 0.1f < frictionless && frictionless > 1.4f,
			"FleX dynamic friction did not control sliding");

		const int upper = solver->AddRigid(samples, b, 12, 1);
		Check(lower && upper && !solver->ResetRigid(first, b), "Unexpected handle reuse");
		Check(!solver->ResetRigid(lower, cMath::MatrixScale(2)), "Invalid saved pose accepted");
		Check(solver->ResetRigid(lower, cMath::MatrixTranslate(cVector3f(0, 1, 0))) &&
			solver->ResetRigid(upper, cMath::MatrixTranslate(cVector3f(0, 1.5f, 0))),
			"Could not restore two rigid bodies");
		step(60);
		Check(solver->GetRigidTransform(upper, pose) && std::abs(pose.GetTranslation().y - (1 + 4*s)) < 0.04f,
			"Upper rigid did not settle on the lower rigid");

		// Drop two boxes onto a wide character collider. Only the held one
		// should pass through it, and both must still collide with the floor.
		auto* holder = world.CreateCharacterBody("Holder", cVector3f(2, 1, 2));
		holder->SetFlexPlayer(true);
		holder->SetPosition(cVector3f(0, 2, 0));
		const auto left = cMath::MatrixTranslate(cVector3f(-0.65f, 3, -0.1f));
		const auto right = cMath::MatrixTranslate(cVector3f(0.13f, 3, -0.1f));
		Check(solver->ResetRigid(lower, left) && solver->ResetRigid(upper, right) &&
			solver->SetHeldRigid(lower, holder), "Could not begin grab");
		step(75);
		Check(solver->GetRigidTransform(lower, pose) && std::abs(pose.GetTranslation().y - 1) < 0.05f,
			"Held rigid hit holder or missed floor");
		Check(solver->GetRigidTransform(upper, pose) && std::abs(pose.GetTranslation().y - 2.5f) < 0.05f,
			"Filtering holder affected another rigid");
		Check(solver->SetHeldRigid(0, nullptr) && solver->ResetRigid(lower, left), "Could not release grab");
		step(75);
		Check(solver->GetRigidTransform(lower, pose) && std::abs(pose.GetTranslation().y - 2.5f) < 0.05f,
			"Release did not restore holder collisions");
		// Filter the existing player collider without disabling other characters.
		auto* npc = world.CreateCharacterBody("NPC", cVector3f(2, 1, 2));
		npc->SetPosition(cVector3f(3, 2, 0));
		settings = defaults;
		settings.mbPlayerCollision = false;
		Check(!npc->IsFlexPlayer() && world.SetFlexSettings(settings), "Could not disable player collision");
		Check(solver->ResetRigid(lower, left) &&
			solver->ResetRigid(upper, cMath::MatrixTranslate(cVector3f(2.7f, 3, -0.1f))), "Could not reset collision probes");
		step(75);
		Check(solver->GetRigidTransform(lower, pose) && std::abs(pose.GetTranslation().y - 1) < 0.05f,
			"Disabled player collider still blocked a rigid");
		Check(solver->GetRigidTransform(upper, pose) && std::abs(pose.GetTranslation().y - 2.5f) < 0.05f,
			"Disabling player collision also disabled NPC collision");
		Check(world.SetFlexSettings(defaults) && solver->ResetRigid(lower, left), "Could not restore player collision");
		step(75);
		Check(solver->GetRigidTransform(lower, pose) && std::abs(pose.GetTranslation().y - 2.5f) < 0.05f,
			"Re-enabled player collider missed rigid");
		solver->ForgetBody(npc->GetCurrentBody());
		world.DestroyCharacterBody(npc);
		solver->ForgetBody(holder->GetCurrentBody());
		world.DestroyCharacterBody(holder);
	}

	void CheckSoftBodies(cPhysicsWorldNewton& world)
	{
		// A beam with overlapping constraints. Bending one end must not
		// prescribe the velocity of every particle in the beam.
		const float s = world.GetFlexSettings().GetSpacing();
		cFlexSoftMesh beam;
		for(int x = 0; x < 14; ++x)
		for(int y = -1; y <= 1; ++y)
		for(int z = -1; z <= 1; ++z)
			beam.particles.emplace_back(x*s, y*s, z*s);
		for(int x = 0; x <= 10; x += 2)
		{
			beam.clusters.emplace_back();
			for(int i = x*9; i < (x+4)*9; ++i) beam.clusters.back().push_back(i);
			beam.centers.emplace_back((x+1.5f)*s, 0.f, 0.f);
		}
		auto solver = iFlexWorld::Create(world.GetFlexSettings());
		Check(solver != nullptr, "No soft body solver");
		const auto pose = cMath::MatrixTranslate(cVector3f(0, 3, 0));
		const int box = solver->AddRigid(beam.particles, cMath::MatrixTranslate(cVector3f(-3, 3, 0)), 10, 1);
		const int handle = solver->AddSoft(beam, pose, 5, 0.5f);
		Check(box && handle && !solver->GetClusterPoses(box), "Failed to create mixed bodies");
		Check(solver->Emit(cVector3f(3, 4, 0), 0, 2) &&
			solver->GetParticleStats().mlParticles == 260, "Shared samples counted more than once");
		auto step = [&](int ticks)
		{
			while(ticks--) Check(solver->Update(world, 1.f/60), "Soft body update failed");
		};
		step(1);
		const auto* poses = solver->GetClusterPoses(handle);
		Check(poses && poses->size() == beam.centers.size(), "Missing solved clusters");
		solver->RemoveRigid(box); // Compacts the beam and rebuilds its rest filter.
		solver->ClearFluid();
		auto* holder = world.CreateCharacterBody("Soft holder", cVector3f(1, 2, 1));
		holder->SetPosition(cVector3f(-4, 2, 0));
		const auto hit = poses->back().GetTranslation();
		cFlexRigidMotion motion;
		Check(solver->SetHeldRigid(handle, holder, &hit) && solver->GetRigidMotion(handle, motion) &&
			(motion.mtxTransform.GetTranslation() - hit).Length() < 1e-4f, "Grip missed the picked cluster");
		for(int i = 0; i < 10; ++i)
		{
			Check(solver->SetRigidVelocity(handle, cVector3f(0, 2, 0), 0), "Failed to lift soft body");
			step(1);
		}
		const auto span = poses->back().GetTranslation() - poses->front().GetTranslation();
		const auto rigidSpan = cMath::MatrixMul3x3(poses->front(), beam.centers.back() - beam.centers.front());
		Check(span.y > 0.05f && (span - rigidSpan).Length() > 0.01f, "Held beam did not bend");
		Check(solver->SetHeldRigid(0, nullptr) && solver->SetRigidVelocity(handle, cVector3f(3, 0, 0), 0),
			"Soft body throw failed");
		const auto start = poses->front().GetTranslation();
		step(8);
		Check(poses->front().GetTranslation().x > start.x + 0.15f, "Throw missed far end of beam");
		Check(solver->ResetRigid(handle, pose), "Soft body reset failed");
		for(size_t i = 0; i < poses->size(); ++i)
			Check(((*poses)[i].GetTranslation() - cMath::MatrixMul(pose, beam.centers[i])).Length() < 1e-4f,
				"Soft reset retained deformed pose");
		step(100);
		for(const auto& p : *poses) Check(p.GetTranslation().y > 0.98f && p.GetTranslation().y < 1.3f,
			"Beam failed to settle on floor");
		solver->RemoveRigid(handle);
		Check(!solver->HasRigids() && !solver->GetClusterPoses(handle) && !solver->GetParticleStats().mlParticles,
			"Removed soft body retained constraints or samples");
		solver->ForgetBody(holder->GetCurrentBody());
		world.DestroyCharacterBody(holder);
	}

	void Run()
	{
		CheckAsset();
		CheckMapSettings();
		CheckMapSession();
		RunFlexMeshTests();
		cPhysicsWorldNewton world;
		world.SetWorld(nullptr);
		world.SetSaveContactPoints(false);
		world.SetWorldSize(cVector3f(-20), cVector3f(20));
		Check(!world.EmitFlexFluid(0, 0, 0), "Accepted a zero-sized emission");
		Check(!world.EmitFlexFluid(0, 0, (std::numeric_limits<int>::max)()), "Accepted an oversized emission");
		Check(!world.EmitFlexFluid(0, cVector3f(std::numeric_limits<float>::quiet_NaN()), 1),
			"Accepted nonfinite velocity");
		iPhysicsBody* floor = CreateFloor(world);
		CheckCapacity(world);
		CheckPhysics(world);
		CheckSurface(world);
		CheckDiffuse(world);
		CheckAreas(world);
		CheckFluidTools(world);
		CheckFluidBall(world);

		// The mixed rigid/fluid and final append tests depend on an exact budget.
		auto budget = world.GetFlexSettings();
		budget.mlMaxParticles = 16000;
		Check(world.SetFlexSettings(budget), "Could not set the mixed solver budget");
		CheckRigids(world);
		CheckSoftBodies(world);
		iPhysicsBody* box = world.CreateBody("Lift", world.CreateBoxShape(cVector3f(1, 0.5f, 1), nullptr));
		box->SetPosition(cVector3f(0, 2, 0));
		box->SetMass(1);
		box->SetGravity(false);
		// Two independent probes, one over the box and one beside it.
		Check(world.EmitFlexFluid(cVector3f(0, 3, 0), 0, 1), "Could not initialize FleX");
		Step(world, 60, 1);
		CheckContact("Box", world.GetFlexParticles()[0].y, 2.25f);
		Check(world.EmitFlexFluid(cVector3f(2, 3, 0), 0, 1), "Could not append probe");
		Step(world, 60, 2);
		CheckContact("Floor", world.GetFlexParticles()[1].y, 1);

		box->Enable();
		box->SetLinearVelocity(cVector3f(0, 0.6f, 0));
		Step(world, 30, 2);
		box->SetLinearVelocity(0);
		Check(box->GetLocalPosition().y > 2.2f, "Newton box did not move");
		const float top = box->GetLocalPosition().y + 0.25f;
		CheckContact("Moving box", world.GetFlexParticles()[0].y, top);

		box->SetCollide(false);
		Step(world, 60, 2);
		CheckContact("Disabled box", world.GetFlexParticles()[0].y, 1);
		box->SetCollide(true);
		Check(world.EmitFlexFluid(cVector3f(-0.2f, 4, 0), 0, 1), "Could not append third probe");
		Step(world, 60, 3);
		CheckContact("Re-enabled box", world.GetFlexParticles()[2].y, top);
		world.DestroyBody(box);
		Step(world, 60, 3);
		CheckContact("Removed box", world.GetFlexParticles()[2].y, 1);
		world.DestroyBody(floor);
		Step(world, 30, 3);
		Check(world.GetFlexParticles()[1].y < 0.5f, "Removed floor still blocks particles");

		world.ClearFlexParticles();
		Step(world, 1, 0);
		CreateFloor(world);
		CheckCompound(world);
		Check(world.EmitFlexFluid(cVector3f(0, 2, 0), 0, 10), "Could not restart fluid");
		Step(world, 60, 1000);
		for (const auto& p : world.GetFlexParticles())
			Check(p.y >= 0.95f, "Fluid leaked through cached floor");

		for (int i = 1; i < 16; ++i)
			Check(world.EmitFlexFluid(cVector3f(float(i % 4), 3, float(i / 4)), 0, 10), "Append failed");
		Check(!world.EmitFlexFluid(0, 0, 1), "Capacity limit was ignored");
		Step(world, 3, 16000);
		// Exercise teardown with an outstanding GPU readback.
		world.Update(1.0f / 60.0f);
	}
}

int hplMain(const tString&)
{
	SetLogFile(L"FlexSmoke.log");
	SetLogMessageCallback([](eLogOutputType, const char* message) { std::fputs(message, stderr); });
	try
	{
		Run();
		std::puts("FleX smoke test passed.");
		return 0;
	}
	catch (const std::exception& e)
	{
		std::fprintf(stderr, "FleX smoke test failed: %s\n", e.what());
		return 1;
	}
}

// Keep a console entry point for MSBuild and supply the engine's hplMain above.
int main() { return hplMain(""); }
