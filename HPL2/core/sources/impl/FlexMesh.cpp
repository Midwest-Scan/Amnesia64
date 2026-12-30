// SPDX-License-Identifier: GPL-3.0-or-later

#include "impl/FlexMesh.h"
#include "graphics/Mesh.h"
#include "graphics/SubMesh.h"
#include "graphics/VertexBuffer.h"
#include "math/Math.h"
#include "scene/Node3D.h"
#include <algorithm>
#include <cmath>

namespace hpl {
	namespace {

		// Bound temporary storage and work independently of the number of
		// occupied cells. A large, thin or intricately folded mesh can be sparse.
		constexpr int MaxAxis = 128;
		constexpr int MaxTriangles = 100000;
		constexpr int MaxProjectionTests = 4000000;

		struct cTriangle { cVector3f p[3]; };

		// Each incident triangle maps one neighbour of a vertex to the next.
		// A closed manifold has exactly one cycle around each welded vertex.
		using tLinks = std::map<std::pair<int, int>, int>;
		const char* CheckLinks(const tLinks& links)
		{
			auto it = links.begin();
			while(it != links.end())
			{
				const int vertex = it->first.first, start = it->first.second;
				int count = 0;
				while(it != links.end() && it->first.first == vertex)
				{
					++count;
					++it;
				}
				int next = start;
				do
				{
					auto edge = links.find({vertex, next});
					if(edge == links.end()) return "mesh has open boundary edges";
					if(--count < 0) return "mesh has non-manifold edges";
					next = edge->second;
				} while(next != start);
				if(count) return "mesh has a non-manifold vertex";
			}
			return nullptr;
		}

		const char* ReadGeometry(cMesh& mesh, const cVector3f& scale, std::vector<cTriangle>& triangles)
		{
			if(mesh.GetSkeleton() || mesh.GetAnimationNum()) return "animated meshes are unsupported";
			std::map<cVector3f, int> welded;
			tLinks links;
			double volume6 = 0;
			for(int s = 0; s < mesh.GetSubMeshNum(); ++s)
			{
				auto* sub = mesh.GetSubMesh(s);
				if(sub->IsCollideShape()) continue;
				auto* vb = sub->GetVertexBuffer();
				if(!vb || !(vb->GetVertexElementFlags() & eVertexElementFlag_Position) ||
					vb->GetElementFormat(eVertexBufferElement_Position) != eVertexBufferElementFormat_Float)
					return "missing floating-point positions";
				const int stride = vb->GetElementNum(eVertexBufferElement_Position);
				if(stride < 3 || stride > 4) return "invalid position stride";
				const int vertexCount = vb->GetVertexNum();
				if(vertexCount <= 0) return "empty vertex buffer";
				const int count = vb->GetIndexNum();
				if(count <= 0 || count % 3) return "expected indexed triangles";
				if(triangles.size() + count / 3 > MaxTriangles) return "mesh exceeds triangle budget";
				const auto* indices = vb->GetIndices();
				const auto* positions = vb->GetFloatArray(eVertexBufferElement_Position);
				if(!indices || !positions) return "missing mesh data";

				// Match the static node hierarchy used by cMeshEntity.
				cMatrixf transform = cMath::MatrixScale(scale);
				if(mesh.GetNodeNum())
				{
					auto* node = mesh.GetNodeByName(sub->GetName());
					if(!node) return "missing transform for submesh";
					transform = cMath::MatrixMul(transform, node->GetWorldMatrix());
				}
				for(int i = 0; i < count; i += 3)
				{
					cTriangle triangle;
					int ids[3];
					for(int j = 0; j < 3; ++j)
					{
						const size_t index = indices[i + j];
						if(index >= static_cast<size_t>(vertexCount)) return "index outside vertex buffer";
						const float* v = positions + index * stride;
						auto& p = triangle.p[j];
						p = cMath::MatrixMul(transform, cVector3f(v[0], v[1], v[2]));
						for(float f : p.v)
							if(!std::isfinite(f)) return "non-finite vertex position";
						// HPL splits positions at UV seams and hard normals.
						ids[j] = welded.emplace(p, static_cast<int>(welded.size())).first->second;
					}
					const auto& p = triangle.p;
					const auto normal = cMath::Vector3Cross(p[1] - p[0], p[2] - p[0]);
					if(normal.SqrLength() <= 1e-24f) return "degenerate triangle";
					if(!triangles.empty()) volume6 += cMath::Vector3Dot(normal, p[0] - triangles.front().p[0]);
					triangles.push_back(triangle);
					for(int j = 0; j < 3; ++j)
						if(!links.emplace(std::make_pair(ids[j], ids[(j+1)%3]), ids[(j+2)%3]).second)
							return "inconsistent winding or non-manifold edge";
				}
			}
			if(const char* error = CheckLinks(links)) return error;
			if(!std::isfinite(volume6) || std::abs(volume6) < 1e-12) return "no enclosed mesh volume";
			// Orient the shell consistently for inward sampling. Volume filling
			// projects both windings identically.
			if(volume6 < 0)
				for(auto& t : triangles) std::swap(t.p[1], t.p[2]);
			return nullptr;
		}

		double Edge(const cVector3f& a, const cVector3f& b, double x, double y)
		{
			return (a.x - x) * (b.y - y) - (a.y - y) * (b.x - x);
		}

		// Half-open projected triangles count a ray on a shared edge just once.
		bool Inside(double weight, const cVector3f& a, const cVector3f& b)
		{
			return weight > 0 || (weight == 0 && (a.y < b.y || (a.y == b.y && a.x < b.x)));
		}

		// Retain the lattice only while constructing soft-body clusters. Particle
		// expansion moves rest positions without changing their neighbourhoods.
		struct cSoftGrid
		{
			cVector3l size;
			std::vector<int> indices;
			int Cell(int x, int y, int z) const { return x + size.x * (y + size.y * z); }

			// Keep a nearby limb across an air gap out of this constraint.
			bool Connected(int x, int y, int z, int i, int j, int k) const
			{
				const int steps = (std::max)({std::abs(x-i), std::abs(y-j), std::abs(z-k)});
				for(int t = 1; t < steps; ++t)
				{
					auto lerp = [&](int a, int b) { return (a*(steps-t) + b*t + steps/2) / steps; };
					if(indices[Cell(lerp(x,i), lerp(y,j), lerp(z,k))] < 0) return false;
				}
				return true;
			}
		};

		// A volume-only fill can miss a narrow wrist or ankle entirely. Sample
		// half a cell inside each face so the surface of the particles follows
		// the mesh. Snap to the volume lattice to avoid duplicate particles.
		bool SampleShell(const std::vector<cTriangle>& triangles, const cVector3f& origin,
			float spacing, const cVector3l& n, std::vector<unsigned char>& solid)
		{
			int work = 0;
			for(const auto& t : triangles)
			{
				const auto u = (t.p[1] - t.p[0]) / spacing;
				const auto v = (t.p[2] - t.p[0]) / spacing;
				auto normal = cMath::Vector3Cross(u,v);
				normal.Normalize();
				const auto a = (t.p[0] - origin) / spacing - normal * 0.5f;
				const float edge = (std::max)({u.Length(), v.Length(), (u-v).Length()});
				const int steps = (std::max)(1, int(std::ceil(2 * edge)));
				work += (steps+1) * (steps+2) / 2;
				if(work > MaxProjectionTests) return false;
				for(int i = 0; i <= steps; ++i)
				for(int j = 0; j <= steps-i; ++j)
				{
					const auto p = a + (u * float(i) + v * float(j)) / float(steps);
					cVector3l cell;
					for(int k = 0; k < 3; ++k)
						cell.v[k] = (std::max)(1, (std::min)(n.v[k], int(p.v[k] + 1.5f)));
					solid[cell.x + (n.x+2) * (cell.y + (n.y+2)*cell.z)] = 1;
				}
			}
			return true;
		}

		const char* Sample(const std::vector<cTriangle>& triangles, float expansion, int maxParticles, float spacing,
			std::vector<cVector3f>& out, cSoftGrid* grid = nullptr)
		{
			cVector3f lower = triangles.front().p[0], upper = lower;
			for(const auto& t : triangles)
			for(const auto& p : t.p)
			{
				lower = cMath::Vector3Min(lower, p);
				upper = cMath::Vector3Max(upper, p);
			}

			cVector3l n;
			cVector3f origin;
			for(int i = 0; i < 3; ++i)
			{
				const float extent = upper.v[i] - lower.v[i];
				if(extent > MaxAxis * spacing) return "mesh exceeds sampling grid";
				n.v[i] = static_cast<int>(extent / spacing + 0.5f);
				if(n.v[i] < 2) return "mesh too thin for particle spacing";
				origin.v[i] = lower.v[i] + 0.5f * (extent - (n.v[i]-1) * spacing);
			}

			// Rasterize each triangle into the columns it covers. Its depth
			// gives an entry or exit for a ray through that column along +Z.
			std::vector<std::vector<double>> hits(n.x * n.y);
			int tests = 0;
			for(const auto& t : triangles)
			{
				const auto& a = t.p[0];
				auto b = t.p[1], c = t.p[2];
				const double area = Edge(b, c, a.x, a.y);
				if(area == 0) continue;
				if(area < 0) std::swap(b, c);
				const auto lo = (cMath::Vector3Min(a, cMath::Vector3Min(b,c)) - origin) / spacing;
				const auto hi = (cMath::Vector3Max(a, cMath::Vector3Max(b,c)) - origin) / spacing;
				for(int y = (std::max)(0, int(lo.y)); y < n.y && y <= std::ceil(hi.y); ++y)
				for(int x = (std::max)(0, int(lo.x)); x < n.x && x <= std::ceil(hi.x); ++x)
				{
					if(++tests > MaxProjectionTests) return "mesh exceeds sampling work budget";
					const double px = origin.x + x * spacing, py = origin.y + y * spacing;
					const double u = Edge(b,c,px,py), v = Edge(c,a,px,py), w = Edge(a,b,px,py);
					if(Inside(u,b,c) && Inside(v,c,a) && Inside(w,a,b))
						hits[y*n.x+x].push_back((u*a.z + v*b.z + w*c.z) / (u+v+w));
				}
			}

			// Pad by one empty cell on every side so boundary normals can
			// use the same central differences throughout the volume.
			const int row = n.x + 2, plane = row * (n.y + 2);
			std::vector<unsigned char> solid(plane * (n.z + 2));
			if(grid && !SampleShell(triangles, origin, spacing, n, solid)) return "mesh exceeds shell sampling budget";
			int count = grid ? int(std::count(solid.begin(), solid.end(), 1)) : 0;
			if(count > maxParticles) return "mesh exceeds solver particle capacity";
			for(int y = 0; y < n.y; ++y)
			for(int x = 0; x < n.x; ++x)
			{
				auto& column = hits[y*n.x+x];
				if(column.size() % 2) return "unpaired mesh surface crossing";
				std::sort(column.begin(), column.end());
				size_t i = 0;
				for(int z = 0; z < n.z; ++z)
				{
					while(i < column.size() && column[i] <= origin.z + z*spacing) ++i;
					if(i % 2 == 0) continue;
					auto& cell = solid[(z+1)*plane + (y+1)*row + x+1];
					if(!cell && ++count > maxParticles) return "mesh exceeds solver particle capacity";
					cell = 1;
				}
			}
			if(count < 4) return "too few particles to form a body";
			if(grid)
			{
				grid->size = n;
				grid->indices.assign(n.x * n.y * n.z, -1);
			}
			out.reserve(count);
			for(int z = 0; z < n.z; ++z)
			for(int y = 0; y < n.y; ++y)
			for(int x = 0; x < n.x; ++x)
			{
				const int i = (z+1)*plane + (y+1)*row + x+1;
				if(!solid[i]) continue;
				cVector3f p = origin + cVector3f(float(x), float(y), float(z)) * spacing;
				if(expansion != 0)
				{
					cVector3f normal{float(solid[i-1] - solid[i+1]), float(solid[i-row] - solid[i+row]),
						float(solid[i-plane] - solid[i+plane])};
					if(normal.Normalize() > 0) p += normal * expansion;
				}
				if(grid) grid->indices[grid->Cell(x,y,z)] = int(out.size());
				out.push_back(p);
			}
			// A narrow diagonal mesh can span several cells on each axis
			// yet leave only a single line or sheet of occupied cells.
			const auto axis = out[1] - out[0];
			cVector3f normal;
			for(const auto& p : out)
			{
				if(normal.SqrLength() == 0)
				{
					normal = cMath::Vector3Cross(axis, p - out[0]);
					if(normal.Normalize() < 1e-7f) normal = 0;
				}
				else if(std::abs(cMath::Vector3Dot(normal, p - out[0])) > 1e-5f) return nullptr;
			}
			return "sampled particles do not span a volume";
		}

		// Keep the membership graph connected. A particle can occur in many
		// regions but belongs to one solver group and has one mass.
		const char* Cluster(const cSoftGrid& grid, float step, float radius, cFlexSoftMesh& mesh)
		{
			const auto& n = grid.size;
			const int reach = int(radius);
			const int count = int(mesh.particles.size());
			std::vector<bool> covered(count);
			std::vector<int> roots(count);
			for(int i = 0; i < count; ++i) roots[i] = i;
			auto root = [&](int i)
			{
				while(roots[i] != i) i = roots[i] = roots[roots[i]];
				return i;
			};
			int work = 0, links = 0;
			for(int z = 0; z < n.z; ++z)
			for(int y = 0; y < n.y; ++y)
			for(int x = 0; x < n.x; ++x)
			{
				const int seed = grid.indices[grid.Cell(x,y,z)];
				if(seed < 0 || covered[seed]) continue;
				std::vector<int> members, nearby;
				cVector3f sum, axis;
				bool hasRotation = false;
				for(int k = (std::max)(z-reach, 0); k <= (std::min)(z+reach, n.z-1); ++k)
				for(int j = (std::max)(y-reach, 0); j <= (std::min)(y+reach, n.y-1); ++j)
				for(int i = (std::max)(x-reach, 0); i <= (std::min)(x+reach, n.x-1); ++i)
				{
					if(++work > 32000000) return "mesh exceeds cluster sampling budget";
					const int index = grid.indices[grid.Cell(i,j,k)];
					if(index < 0) continue;
					const int d2 = (i-x)*(i-x) + (j-y)*(j-y) + (k-z)*(k-z);
					if(d2 > radius * radius || !grid.Connected(x,y,z,i,j,k)) continue;
					if(d2 < step * step) nearby.push_back(index);
					members.push_back(index);
					sum += mesh.particles[index];
					// A line of samples cannot determine a cluster's rotation.
					if(!hasRotation && index != seed)
					{
						const auto delta = mesh.particles[index] - mesh.particles[seed];
						if(axis.SqrLength() == 0) axis = delta;
						else hasRotation = cMath::Vector3Cross(axis, delta).SqrLength() >
							1e-6f * axis.SqrLength() * delta.SqrLength();
					}
				}
				if(!hasRotation || members.size() < 4) continue;
				links += int(members.size());
				if(mesh.clusters.size() >= 16384 || links > 1000000) return "mesh exceeds soft body cluster budget";
				for(int i : nearby) covered[i] = true;
				const int parent = root(seed);
				for(int i : members) roots[root(i)] = parent;
				mesh.centers.push_back(sum / float(members.size()));
				mesh.clusters.push_back(std::move(members));
			}
			if(mesh.clusters.size() < 2 || std::all_of(mesh.clusters.begin(), mesh.clusters.end(),
				[&](const std::vector<int>& c){ return c.size() == mesh.particles.size(); }))
				return "too few distinct soft body clusters; reduce particle or cluster spacing and radius";
			for(int i = 1; i < count; ++i)
				if(root(i) != root(0)) return "disconnected soft body samples; reduce particle spacing or increase cluster radius";
			return nullptr;
		}

		bool Validate(cMesh* mesh, const cVector3f& scale, float expansion, float spacing, tString& error)
		{
			error.clear();
			if(!mesh) error = "missing mesh";
			for(float s : scale.v)
				if(!std::isfinite(s) || s <= 0) error = "expected finite, positive scale";
			if(!std::isfinite(spacing) || spacing <= 0) error = "expected finite, positive particle spacing";
			else if(!std::isfinite(expansion) || std::abs(expansion) >= spacing * 0.5f)
				error = "absolute ParticleExpansion must be less than half the particle spacing";
			return error.empty();
		}

		tWString MeshPath(cMesh* mesh)
		{
			tWString path = mesh->GetFullPath();
			if(path.empty()) path.assign(mesh->GetName().begin(), mesh->GetName().end());
			return path;
		}
	}

	const std::vector<cVector3f>* cFlexMeshCache::Get(cMesh* mesh, const cVector3f& scale,
		float expansion, tString& error)
	{
		if(!Validate(mesh, scale, expansion, mfSpacing, error)) return nullptr;
		tKey key(MeshPath(mesh), scale, expansion);
		auto it = mSamples.find(key);
		if(it != mSamples.end()) return &it->second;

		std::vector<cTriangle> triangles;
		std::vector<cVector3f> particles;
		if(const char* why = ReadGeometry(*mesh, scale, triangles)) error = why;
		else if(const char* why = Sample(triangles, expansion, mlMaxParticles, mfSpacing, particles)) error = why;
		if(!error.empty()) return nullptr;
		return &mSamples.emplace(std::move(key), std::move(particles)).first->second;
	}

	const cFlexSoftMesh* cFlexMeshCache::GetSoft(cMesh* mesh, const cVector3f& scale, float expansion,
		float clusterSpacing, float clusterRadius, tString& error)
	{
		if(!Validate(mesh, scale, expansion, mfSpacing, error)) return nullptr;
		if(!(clusterSpacing >= 1 && clusterSpacing <= 4 && clusterRadius >= 1.5f &&
			clusterRadius <= 6 && clusterRadius >= clusterSpacing))
		{
			error = "invalid soft body cluster spacing or radius";
			return nullptr;
		}
		auto key = std::make_tuple(tKey(MeshPath(mesh), scale, expansion), clusterSpacing, clusterRadius);
		auto it = mSoftSamples.find(key);
		if(it != mSoftSamples.end()) return &it->second;

		std::vector<cTriangle> triangles;
		cSoftGrid grid;
		cFlexSoftMesh result;
		if(const char* why = ReadGeometry(*mesh, scale, triangles)) error = why;
		else if(const char* why = Sample(triangles, expansion, mlMaxParticles, mfSpacing, result.particles, &grid)) error = why;
		else if(const char* why = Cluster(grid, clusterSpacing, clusterRadius, result)) error = why;
		if(!error.empty()) return nullptr;
		return &mSoftSamples.emplace(std::move(key), std::move(result)).first->second;
	}
}
