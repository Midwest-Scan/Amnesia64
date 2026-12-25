// SPDX-License-Identifier: GPL-3.0-or-later
// Headless integration test. Requires a real FleX runtime and GPU.
#include "impl/CollideShapeNewton.h"
#include "impl/PhysicsWorldNewton.h"
#include "impl/FlexWorld.h"
#include "resources/EntityLoader_Flex.h"
#include "resources/XmlDocument.h"
#include "FlexMeshTests.h"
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
		Check(asset.Parse(&root, error) && asset.mfStiffness == 1 && asset.mfExpansion == 0,
			"Unexpected defaults");
		body->SetAttribute("Stiffness", "1.1");
		Check(!asset.Parse(&root, error), "Excess stiffness accepted");
		body->SetAttribute("Stiffness", "0.9");
		body->SetAttribute("ParticleExpansion", "-2");
		Check(!asset.Parse(&root, error), "Excess expansion accepted");
		body->SetAttribute("ParticleExpansion", "0.012");
		Check(asset.Parse(&root, error), "Valid asset rejected");
		mesh->SetAttribute("Filename", "box.ent");
		Check(!asset.Parse(&root, error), "Invalid mesh type accepted");
	}

	void CheckRigids(cPhysicsWorldNewton& world)
	{
		auto solver = iFlexWorld::Create();
		Check(solver != nullptr, "No GPU solver");
		const float s = iPhysicsWorld::FlexSpacing;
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
		Check(!solver->AddRigid(samples, b, 0, 1), "Zero mass accepted");
		Check(!solver->AddRigid(samples, cMath::MatrixScale(2), 12, 1), "Scale in pose accepted");
		// 25^3 fits alone but exceeds capacity with the two 192-particle bodies.
		Check(!solver->Emit(0, 0, 25), "Ignored rigid particle budget");
		auto step = [&](int ticks)
		{
			while(ticks--) Check(solver->Update(world, 1.0f/60), "Rigid update failed");
		};
		cMatrixf pose;
		step(12);
		Check(solver->GetParticles().empty(), "Rigid samples escaped into fluid renderer");
		Check(solver->GetRigidTransform(second, pose), "Missing second rigid");
		Check(std::abs(pose.m[0][2] - b.m[0][2]) < 0.005f &&
			std::abs(pose.GetTranslation().x - 2) < 0.005f &&
			std::abs(pose.GetTranslation().z - 1) < 0.005f, "Wrong rotation or pivot correction");
		float y = pose.GetTranslation().y;
		Check(y < 2.9f && y > 2.6f, "Gravity did not affect the rigid");
		solver->RemoveRigid(first);
		Check(!solver->GetRigidTransform(first, pose), "Removed handle is still valid");
		Check(solver->Emit(0, 0, 1), "Could not emit alongside rigids");
		step(1);
		solver->ClearFluid();
		step(1);
		Check(solver->GetParticles().empty() && solver->GetRigidTransform(second, pose)
			&& pose.GetTranslation().y < y - 0.04f, "Deletion or clear lost rigid momentum");
		step(90);
		Check(solver->GetRigidTransform(second, pose) && std::abs(pose.GetTranslation().y - 1) < 0.05f,
			"Rigid did not settle on the cached floor");
		// A single fluid particle should rest on the rigid, then fall when it is removed.
		const cVector3f probe = cMath::MatrixMul(pose, cVector3f(4*s, 0.7f, 0));
		Check(solver->Emit(probe, 0, 1), "Cannot emit after clearing");
		step(60);
		Check(solver->GetParticles()[0].y > 1.20f, "Fluid failed to collide with rigid");
		solver->RemoveRigid(second);
		step(60);
		Check(!solver->HasRigids(), "Stale rigid after removing the last body");
		CheckContact("Removed rigid", solver->GetParticles()[0].y, 1);
		solver->ClearFluid();
		const int lower = solver->AddRigid(samples, a, 12, 1);
		const int upper = solver->AddRigid(samples, b, 12, 1);
		Check(lower && upper && !solver->ResetRigid(first, b), "Unexpected handle reuse");
		Check(!solver->ResetRigid(lower, cMath::MatrixScale(2)), "Invalid saved pose accepted");
		Check(solver->ResetRigid(lower, cMath::MatrixTranslate(cVector3f(0, 1, 0))) &&
			solver->ResetRigid(upper, cMath::MatrixTranslate(cVector3f(0, 1.5f, 0))),
			"Could not restore two rigid bodies");
		step(60);
		Check(solver->GetRigidTransform(upper, pose) && std::abs(pose.GetTranslation().y - (1 + 4*s)) < 0.04f,
			"Upper rigid did not settle on the lower rigid");
	}

	void Run()
	{
		CheckAsset();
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
		CheckRigids(world);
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
