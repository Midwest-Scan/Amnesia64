// SPDX-License-Identifier: GPL-3.0-or-later

#include "impl/FlexSkin.h"
#include "graphics/Mesh.h"
#include "graphics/SubMesh.h"
#include "graphics/VertexBuffer.h"
#include "math/Math.h"
#include "scene/MeshEntity.h"
#include "scene/SubMeshEntity.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <utility>

namespace hpl {
	namespace {

		// A temporary k-d tree avoids testing every vertex against every cluster.
		// The same position always gets the same influences across UV/normal seams.
		class cClusterTree
		{
			const std::vector<cVector3f>& centers;
			std::vector<int> order;
			using tNearest = std::array<std::pair<float, int>, 4>;

			void Build(int lo, int hi, int axis)
			{
				if(hi - lo < 2) return;
				const int mid = (lo + hi) / 2;
				std::nth_element(order.begin() + lo, order.begin() + mid, order.begin() + hi,
					[&](int a, int b) { return centers[a].v[axis] < centers[b].v[axis]; });
				Build(lo, mid, (axis + 1) % 3);
				Build(mid + 1, hi, (axis + 1) % 3);
			}

			void Search(const cVector3f& p, int lo, int hi, int axis, tNearest& best) const
			{
				if(lo >= hi) return;
				const int mid = (lo + hi) / 2, index = order[mid];
				const auto delta = p - centers[index];
				const auto candidate = std::make_pair(delta.SqrLength(), index);
				if(candidate < best.back())
				{
					auto pos = std::lower_bound(best.begin(), best.end(), candidate);
					std::move_backward(pos, best.end() - 1, best.end());
					*pos = candidate;
				}
				const float d = delta.v[axis];
				const int next = (axis + 1) % 3;
				Search(p, d < 0 ? lo : mid + 1, d < 0 ? mid : hi, next, best);
				if(d*d <= best.back().first)
					Search(p, d < 0 ? mid + 1 : lo, d < 0 ? hi : mid, next, best);
			}
		public:
			explicit cClusterTree(const std::vector<cVector3f>& points) : centers(points), order(points.size())
			{
				std::iota(order.begin(), order.end(), 0);
				Build(0, static_cast<int>(order.size()), 0);
			}

			void Weights(const cVector3f& p, std::array<int, 4>& indices, std::array<float, 4>& weights) const
			{
				tNearest best;
				best.fill({(std::numeric_limits<float>::max)(), -1});
				Search(p, 0, static_cast<int>(order.size()), 0, best);
				float total = 0;
				for(size_t i = 0; i < best.size(); ++i)
				{
					indices[i] = best[i].second;
					weights[i] = indices[i] < 0 ? 0.f : 1.f / (best[i].first + 1e-8f);
					total += weights[i];
				}
				for(float& weight : weights) weight /= total;
			}
		};

		cVector3f Read(const float* v) { return {v[0], v[1], v[2]}; }
		void Write(float* dst, const cVector3f& v)
		{
			dst[0] = v.x;
			dst[1] = v.y;
			dst[2] = v.z; // Keep position.w and the tangent handedness.
		}
	}

	bool cFlexSkin::Bind(cMeshEntity* entity, const cVector3f& scale,
		const std::vector<cVector3f>& centers, tString& error)
	{
		error.clear();
		mvParts.clear();
		if(!entity || entity->GetMesh()->GetSkeleton() || entity->GetMesh()->GetAnimationNum() || centers.empty())
		{
			error = "soft skin requires an unanimated mesh and shape-matching clusters";
			return false;
		}
		mvCenters = centers;
		mvPalette.resize(centers.size());
		const cClusterTree tree(centers);
		for(int i = 0; i < entity->GetSubMeshEntityNum(); ++i)
		{
			auto* sub = entity->GetSubMeshEntity(i);
			if(sub->GetSubMesh()->IsCollideShape()) continue;
			auto* vb = sub->GetSubMesh()->GetVertexBuffer();
			const int posStride = vb->GetElementNum(eVertexBufferElement_Position);
			const int normStride = vb->GetElementNum(eVertexBufferElement_Normal);
			const int tanStride = vb->GetElementNum(eVertexBufferElement_Texture1Tangent);
			if((normStride && (normStride < 3 || vb->GetElementFormat(eVertexBufferElement_Normal) != eVertexBufferElementFormat_Float)) ||
				(tanStride && (tanStride < 3 || vb->GetElementFormat(eVertexBufferElement_Texture1Tangent) != eVertexBufferElementFormat_Float)))
			{
				error = "soft skin expects floating-point normals and tangents";
				return false;
			}
			if(!sub->CreateDynamicVertexBuffer())
			{
				error = "cannot allocate soft body vertex buffer";
				return false;
			}
			// Match the scaled model coordinates used by the volume sampler.
			const auto bind = cMath::MatrixMul(cMath::MatrixScale(scale), sub->GetLocalMatrix());
			mvParts.emplace_back();
			auto& part = mvParts.back();
			part.sub = sub;
			part.toLocal = cMath::MatrixInverse(bind);
			part.normalToLocal = bind.GetTranspose();
			for(float v : part.toLocal.v)
				if(!std::isfinite(v))
				{
					error = "singular soft body submesh transform";
					return false;
				}
			const auto normalBind = part.toLocal.GetTranspose();
			const auto* positions = vb->GetFloatArray(eVertexBufferElement_Position);
			const auto* normals = vb->GetFloatArray(eVertexBufferElement_Normal);
			const auto* tangents = vb->GetFloatArray(eVertexBufferElement_Texture1Tangent);
			part.vertices.resize(vb->GetVertexNum());
			for(size_t j = 0; j < part.vertices.size(); ++j)
			{
				auto& v = part.vertices[j];
				v.position = cMath::MatrixMul(bind, Read(positions + j*posStride));
				if(!std::isfinite(v.position.SqrLength()))
				{
					error = "non-finite soft body skin position";
					return false;
				}
				if(normals) v.normal = cMath::MatrixMul3x3(normalBind, Read(normals + j*normStride));
				if(tangents) v.tangent = cMath::MatrixMul3x3(bind, Read(tangents + j*tanStride));
				tree.Weights(v.position, v.indices, v.weights);
			}
		}
		if(mvParts.empty()) error = "no visible soft body submeshes";
		return error.empty();
	}

	void cFlexSkin::Update(const std::vector<cMatrixf>& poses, const cMatrixf& transform)
	{
		if(poses.size() != mvCenters.size()) return;
		// The entity already carries its pivot transform. Apply only the
		// deformation relative to that pose, starting from the bind mesh each tick.
		const auto inverse = cMath::MatrixInverse(transform);
		for(size_t i = 0; i < poses.size(); ++i)
		{
			auto& matrix = mvPalette[i];
			matrix = cMath::MatrixMul(inverse, poses[i]);
			matrix.SetTranslation(matrix.GetTranslation() - cMath::MatrixMul3x3(matrix, mvCenters[i]));
		}
		for(const auto& part : mvParts)
		{
			auto* vb = part.sub->GetVertexBuffer();
			auto* positions = vb->GetFloatArray(eVertexBufferElement_Position);
			auto* normals = vb->GetFloatArray(eVertexBufferElement_Normal);
			auto* tangents = vb->GetFloatArray(eVertexBufferElement_Texture1Tangent);
			const int posStride = vb->GetElementNum(eVertexBufferElement_Position);
			const int normStride = vb->GetElementNum(eVertexBufferElement_Normal);
			const int tanStride = vb->GetElementNum(eVertexBufferElement_Texture1Tangent);
			cVector3f lo, hi;
			for(size_t j = 0; j < part.vertices.size(); ++j)
			{
				const auto& v = part.vertices[j];
				cVector3f p, n, t;
				for(size_t k = 0; k < v.indices.size() && v.indices[k] >= 0; ++k)
				{
					const auto& matrix = mvPalette[v.indices[k]];
					p += cMath::MatrixMul(matrix, v.position) * v.weights[k];
					n += cMath::MatrixMul3x3(matrix, v.normal) * v.weights[k];
					t += cMath::MatrixMul3x3(matrix, v.tangent) * v.weights[k];
				}
				p = cMath::MatrixMul(part.toLocal, p);
				Write(positions + j*posStride, p);
				lo = j ? cMath::Vector3Min(lo, p) : p;
				hi = j ? cMath::Vector3Max(hi, p) : p;
				if(normals)
				{
					n = cMath::MatrixMul3x3(part.normalToLocal, n);
					n.Normalize();
					Write(normals + j*normStride, n);
				}
				if(tangents)
				{
					t = cMath::MatrixMul3x3(part.toLocal, t);
					t -= n * cMath::Vector3Dot(n, t);
					t.Normalize();
					Write(tangents + j*tanStride, t);
				}
			}
			tVertexElementFlag flags = eVertexElementFlag_Position;
			if(normals) flags |= eVertexElementFlag_Normal;
			if(tangents) flags |= eVertexElementFlag_Texture1;
			vb->UpdateVertexPrefix(flags, vb->GetVertexNum());
			auto& triangles = *part.sub->GetTriangleVecPtr();
			if(!triangles.empty())
				cMath::CreateTriangleData(triangles, vb->GetIndices(), vb->GetIndexNum(), positions, posStride, vb->GetVertexNum());
			part.sub->GetBoundingVolume()->SetLocalMinMax(lo, hi);
			part.sub->SetTransformUpdated();
		}
	}
}
