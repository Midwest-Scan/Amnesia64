// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "graphics/Mesh.h"
#include "graphics/SubMesh.h"
#include "impl/FlexMesh.h"
#include "impl/VertexBufferOGL_Array.h"
#include "physics/PhysicsWorld.h"
#include "scene/Node3D.h"
#include "system/MemoryManager.h"
#include <algorithm>
#include <limits>
#include <stdexcept>

inline void RunFlexMeshTests()
{
	using namespace hpl;
	const float spacing = cFlexSettings().GetSpacing();
	cMesh mesh("Box", L"test/box.dae", nullptr, nullptr);
	auto* node = mesh.GetRootNode()->CreateChild("Cube");
	const cVector3f offset(0.25f, -0.5f, 0.25f);
	node->SetPosition(offset);
	mesh.AddNode(node);
	auto* vb = hplNew(cVertexBufferOGL_Array, (nullptr, eVertexBufferDrawType_Tri,
		eVertexBufferUsageType_Static, 36, 36));
	mesh.CreateSubMesh("Cube")->SetVertexBuffer(vb);
	cFlexMeshCache cache(16000, spacing);
	tString error;
	auto reject = [&](const cVector3f& scale, float expansion, const char* reason)
	{
		if(cache.Get(&mesh, scale, expansion, error) || error.empty() || cache.Size())
			throw std::runtime_error(reason);
	};
	reject(1, 0, "Missing positions accepted");
	vb->CreateElementArray(eVertexBufferElement_Position, eVertexBufferElementFormat_Float, 4);
	reject(1, 0, "Empty geometry accepted");

	// Split all seams. The diagonal on each face passes through cell centres.
	const int corners[] = {0,2,3, 0,3,1, 4,5,7, 4,7,6, 0,1,5, 0,5,4,
		2,6,7, 2,7,3, 0,4,6, 0,6,2, 1,3,7, 1,7,5};
	for(int i : corners)
	{
		cVector3f p(float(i & 1), float((i >> 1) & 1), float((i >> 2) & 1));
		vb->AddVertexVec3f(eVertexBufferElement_Position, p * (4 * spacing));
		vb->AddIndex(vb->GetIndexNum());
	}
	reject(0, 0, "Zero scale accepted");
	reject(-1, 0, "Negative scale accepted");
	reject(1, -0.5f * spacing, "Collapsing expansion accepted");
	reject(1, std::numeric_limits<float>::quiet_NaN(), "NaN expansion accepted");
	reject(0.1f, 0, "Sub-resolution geometry accepted");
	// The same 30x30x30 fill should fit exactly in a larger world.
	reject(7.5f, 0, "Oversized particle cluster accepted");
	cFlexMeshCache large(27000, spacing);
	const auto* largeFill = large.Get(&mesh, 7.5f, 0, error);
	if(!largeFill || largeFill->size() != 27000)
		throw std::runtime_error("Mesh filling ignored the increased particle limit");
	cFlexMeshCache small(63, spacing);
	if(small.Get(&mesh, 1, 0, error) || error.empty() || small.Size())
		throw std::runtime_error("Mesh filling ignored the reduced particle limit");
	reject(1000, 0, "Oversized sampling grid accepted");
	auto* indices = vb->GetIndices();
	indices[0] = 36;
	reject(1, 0, "Out-of-range vertex index accepted");
	indices[0] = 1;
	reject(1, 0, "Degenerate triangle accepted");
	indices[1] = 0;
	reject(1, 0, "Inconsistent winding accepted");
	indices[0] = 0;
	indices[1] = 1;
	vb->ResizeIndices(33);
	reject(1, 0, "Open mesh accepted");
	for(int i = 33; i < 36; ++i) vb->AddIndex(i);
	auto* positions = vb->GetFloatArray(eVertexBufferElement_Position);
	positions[0] = std::numeric_limits<float>::infinity();
	reject(1, 0, "Nonfinite vertex accepted");
	positions[0] = 0;
	for(int i = 0; i < 36; ++i)
		positions[4*i+2] = positions[4*i] + 0.05f * positions[4*i+2];
	reject(1, 0, "Coplanar sample cluster accepted");
	for(int i = 0; i < 36; ++i) positions[4*i+2] = (corners[i] & 4) ? 4 * spacing : 0;

	const auto* samples = cache.Get(&mesh, 1, 0, error);
	if(!samples) throw std::runtime_error(error);
	if(samples->size() != 64 || (samples->front() - offset - cVector3f(spacing * 0.5f)).Length() > 1e-5f)
		throw std::runtime_error("Incorrect cube fill or node transform");
	cFlexMeshCache coarse(64, 2 * spacing);
	const auto* coarseFill = coarse.Get(&mesh, 1, 0, error);
	if(!coarseFill || coarseFill->size() != 8 || (coarseFill->front() - offset - cVector3f(spacing)).Length() > 1e-5f)
		throw std::runtime_error("Mesh filling ignored custom particle spacing");
	const auto* scaled = cache.Get(&mesh, cVector3f(1, 0.5f, 2), 0, error);
	if(!scaled || scaled == samples || scaled->size() != 64 ||
		(scaled->front() - offset * cVector3f(1, 0.5f, 2) - cVector3f(spacing * 0.5f)).Length() > 1e-5f)
		throw std::runtime_error("Incorrect nonuniform scale");
	const auto* expanded = cache.Get(&mesh, 1, 0.01f, error);
	if(!expanded || expanded->size() != 64 || expanded->front().x >= samples->front().x ||
		(*expanded)[21] != (*samples)[21])
		throw std::runtime_error("Expansion should move the surface and preserve interior samples");
	if(cache.Get(&mesh, 1, 0, error) != samples || cache.Size() != 3 || !error.empty())
		throw std::runtime_error("Mesh cache did not reuse matching samples");
	const auto* soft = cache.GetSoft(&mesh, cVector3f(1, 3, 1), 0, 1.5f, 2.5f, error);
	if(!soft || soft->clusters.size() < 2 || soft->clusters.size() != soft->centers.size())
		throw std::runtime_error("Could not cluster a watertight soft mesh");
	const auto* wider = cache.GetSoft(&mesh, cVector3f(1, 3, 1), 0, 1.5f, 3, error);
	if(!wider || wider == soft || cache.GetSoft(&mesh, cVector3f(1, 3, 1), 0, 1.5f, 2.5f, error) != soft)
		throw std::runtime_error("Incorrect soft mesh cache key");
	std::vector<int> coverage(soft->particles.size());
	for(size_t i = 0; i < soft->clusters.size(); ++i)
	{
		cVector3f sum;
		for(int index : soft->clusters[i])
		{
			sum += soft->particles.at(index);
			++coverage.at(index);
		}
		if(soft->clusters[i].empty() || (sum / float(soft->clusters[i].size()) - soft->centers[i]).Length() > 1e-5f)
			throw std::runtime_error("Bad soft body rest center");
	}
	if(std::find(coverage.begin(), coverage.end(), 0) != coverage.end() ||
		*std::max_element(coverage.begin(), coverage.end()) < 2)
		throw std::runtime_error("Soft body samples are uncovered or lack overlapping clusters");
	if(small.GetSoft(&mesh, cVector3f(1, 3, 1), 0, 1.5f, 2.5f, error) || error.empty())
		throw std::runtime_error("Soft mesh ignored capacity");
}
