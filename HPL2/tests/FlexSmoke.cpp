// SPDX-License-Identifier: GPL-3.0-or-later
// Headless integration test. Requires a real FleX runtime and GPU.
#include "impl/CollideShapeNewton.h"
#include "impl/PhysicsWorldNewton.h"
#include "math/Math.h"
#include "physics/PhysicsBody.h"
#include "resources/BinaryBuffer.h"
#include "system/LowLevelSystem.h"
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
		Check(std::abs(y - surface - 0.5f * iPhysicsWorld::FlexSpacing) < 0.01f,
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

	void Run()
	{
		cPhysicsWorldNewton world;
		world.SetWorld(nullptr);
		world.SetSaveContactPoints(false);
		world.SetWorldSize(cVector3f(-20), cVector3f(20));
		Check(!world.EmitFlexFluid(0, 0, 0), "Accepted a zero-sized emission");
		Check(!world.EmitFlexFluid(0, 0, (std::numeric_limits<int>::max)()), "Accepted an oversized emission");
		Check(!world.EmitFlexFluid(0, cVector3f(std::numeric_limits<float>::quiet_NaN()), 1),
			"Accepted nonfinite velocity");
		iPhysicsBody* floor = CreateFloor(world);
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
