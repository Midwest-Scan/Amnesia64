// SPDX-License-Identifier: GPL-3.0-or-later

#include "impl/FlexGeometryNewton.h"
#include "impl/CollideShapeNewton.h"

#include <algorithm>
#include <map>
#include <utility>

namespace hpl {
	namespace {

		// Newton supplies positions per face. Share identical vertices across
		// adjacent faces without welding distinct points on thin surfaces.
		struct cMeshBuilder
		{
			cFlexGeometry& mMesh;
			std::map<cVector3f, int> mIndices;

			int GetIndex(const dFloat* apPoint)
			{
				const cVector3f vPoint(apPoint[0], apPoint[1], apPoint[2]);
				auto result = mIndices.emplace(vPoint, static_cast<int>(mMesh.mvVertices.size()));
				if(result.second) mMesh.mvVertices.push_back(vPoint);
				return result.first->second;
			}
		};

		void AddPolygon(void* apData, int alCount, const dFloat* apFace, int)
		{
			if(alCount < 3) return;
			auto& builder = *static_cast<cMeshBuilder*>(apData);
			// Newton's faces are convex. Keep their winding. CreateFromVertices
			// already reversed the renderer's clockwise indices for physics.
			const int first = builder.GetIndex(apFace);
			int prev = builder.GetIndex(apFace + 3);
			for(int i = 2; i < alCount; ++i)
			{
				const int next = builder.GetIndex(apFace + i * 3);
				if(first != prev && prev != next && next != first)
					builder.mMesh.mvIndices.insert(builder.mMesh.mvIndices.end(), {first, prev, next});
				prev = next;
			}
		}

	}

	void ExtractFlexGeometry(iCollideShape* apShape, std::vector<cFlexGeometry>& avOut)
	{
		if(!apShape) return;

		cFlexGeometry geometry;
		geometry.mtxOffset = apShape->GetOffset();
		switch(apShape->GetType())
		{
		case eCollideShapeType_Compound:
			// HPL compounds store body-relative offsets on the children.
			for(int i = 0; i < apShape->GetSubShapeNum(); ++i)
				ExtractFlexGeometry(apShape->GetSubShape(i), avOut);
			return;
		case eCollideShapeType_Box:
			geometry.mType = cFlexGeometry::Box;
			geometry.mvSize = apShape->GetSize() * 0.5f;
			break;
		case eCollideShapeType_Sphere:
			geometry.mType = cFlexGeometry::Sphere;
			geometry.mvSize.x = apShape->GetRadius();
			break;
		case eCollideShapeType_Capsule:
			geometry.mType = cFlexGeometry::Capsule;
			geometry.mvSize.x = apShape->GetRadius();
			// Match dgCollisionCapsule::Init, including its minimum half segment.
			geometry.mvSize.y = (std::max)(0.01f, apShape->GetHeight() * 0.5f - geometry.mvSize.x);
			break;
		case eCollideShapeType_Mesh:
		case eCollideShapeType_Cylinder:
		case eCollideShapeType_ConvexHull:
		case eCollideShapeType_StaticScene:
		{
			// Query the cooked collision so serialized map trees work too.
			// Newton includes primitive offsets in the returned vertices.
			auto* collision = static_cast<cCollideShapeNewton*>(apShape)->GetNewtonCollision();
			if(!collision) return;
			geometry.mtxOffset = cMatrixf::Identity;
			cMeshBuilder builder{geometry};
			// Newton reads this pointer as a 16-byte-aligned dgMatrix.
			alignas(16) const cMatrixf identity = cMatrixf::Identity;
			NewtonCollisionForEachPolygonDo(collision, identity.v, AddPolygon, &builder);
			if(geometry.mvIndices.empty()) return;
			break;
		}
		default:
			return;
		}
		avOut.push_back(std::move(geometry));
	}

}
