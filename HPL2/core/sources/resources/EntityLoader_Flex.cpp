// SPDX-License-Identifier: GPL-3.0-or-later
#include "resources/EntityLoader_Flex.h"

#include "graphics/Mesh.h"
#include "physics/PhysicsWorld.h"
#include "resources/MeshManager.h"
#include "resources/XmlDocument.h"
#include "scene/MeshEntity.h"
#include "scene/World.h"
#include "system/LowLevelSystem.h"
#include "system/String.h"
#include <cmath>
#include <cstdlib>

namespace hpl {

	static bool ReadFlexNumber(cXmlElement* elem, const char* key, float& result)
	{
		const char* value = elem->GetAttribute(key);
		if(!value) return true; // Use the declared default for optional attributes.
		char* end;
		result = std::strtof(value, &end);
		return end != value && *end == 0 && std::isfinite(result);
	}

	static cXmlElement* FindFlexBody(cXmlElement* root)
	{
		if(!root) return nullptr;
		cXmlElement* body = nullptr;
		auto children = root->GetChildIterator();
		while(children.HasNext())
		{
			auto* child = children.Next();
			if(child->GetType() != eXmlNodeType_Element ||
				(child->GetValue() != "FlexRigidBody" && child->GetValue() != "FlexSoftBody")) continue;
			if(body) return nullptr;
			body = child->ToElement();
		}
		return body;
	}

	bool cFlexAsset::Parse(cXmlElement* root, tString& error)
	{
		// The editor has no solver. Reject only expansions that cannot fit any
		// valid spacing. Loading the map checks against the actual spacing.
		return Parse(root, error, cFlexSettings::MaxRadius);
	}

	bool cFlexAsset::Parse(cXmlElement* root, tString& error, float spacing)
	{
		*this = cFlexAsset();
		error.clear();
		cXmlElement* vars = root ? root->GetFirstElement("UserDefinedVariables") : nullptr;
		cXmlElement* model = root ? root->GetFirstElement("ModelData") : nullptr;
		cXmlElement* mesh = model ? model->GetFirstElement("Mesh") : nullptr;
		const tString type = vars ? vars->GetAttributeString("EntityType") : "";
		mbSoft = type == "FlexSoft";
		if(mbSoft) mfStiffness = 0.5f;
		cXmlElement* body = FindFlexBody(root);
		if(mesh) msMesh = mesh->GetAttributeString("Filename");
		if(!mbSoft && type != "FlexRigid")
			error = "Expected a FlexRigid or FlexSoft entity type";
		else if(msMesh.empty() || cString::ToLowerCase(cString::GetFileExt(msMesh)) != "dae")
			error = "Expected ModelData/Mesh with a Collada .dae Filename";
		else if(!body || body->GetValue() != (mbSoft ? "FlexSoftBody" : "FlexRigidBody"))
			error = "Expected one body definition matching the FleX entity type";
		else if(!ReadFlexNumber(body, "Mass", mfMass) || mfMass <= 0)
			error = "Mass must be a positive number in kilograms";
		else if(!ReadFlexNumber(body, "Stiffness", mfStiffness) || mfStiffness <= 0 || mfStiffness > 1)
			error = "Stiffness must be greater than zero and at most one";
		else if(!ReadFlexNumber(body, "ParticleExpansion", mfExpansion)
			|| !std::isfinite(spacing) || std::abs(mfExpansion) >= spacing * 0.5f)
			error = "ParticleExpansion magnitude must be less than half the particle spacing in metres";
		else if(mbSoft && (!ReadFlexNumber(body, "ClusterSpacing", mfClusterSpacing) ||
			mfClusterSpacing < 1 || mfClusterSpacing > 4))
			error = "ClusterSpacing must be between 1 and 4 particle spacings";
		else if(mbSoft && (!ReadFlexNumber(body, "ClusterRadius", mfClusterRadius) ||
			mfClusterRadius < 1.5f || mfClusterRadius > 6 || mfClusterRadius < mfClusterSpacing))
			error = "ClusterRadius must be between 1.5 and 6 particle spacings and at least ClusterSpacing";
		else
		{
			const tString value = cString::ToLowerCase(body->GetAttributeString("Grabbable", "false"));
			if(value == "true" || value == "1") mbGrabbable = true;
			else if(value != "false" && value != "0") error = "Grabbable must be true or false";
		}
		return error.empty();
	}

	cEntityLoader_Flex::cEntityLoader_Flex(const tString& type) : iEntityLoader(type)
	{
		// These are map-owned, so load them even when Lux recreates its gameplay
		// entities from a save. The actual render mesh is always dynamic.
		mbCreatesStaticEntity = true;
	}

	iEntity3D* cEntityLoader_Flex::Load(const tString& name, int id, bool active, cXmlElement* root,
		const cMatrixf& transform, const cVector3f& scale, cWorld* world,
		const tString& filename, const tWString& fullPath, cResourceVarsObject*)
	{
		if(!active) return nullptr;
		cFlexAsset asset;
		tString error;
		auto reject = [&](const tString& reason) -> iEntity3D*
		{
			Error("FleX body '%s' rejected (asset '%s', mesh '%s'): %s.\n",
				name.c_str(), filename.c_str(), asset.msMesh.c_str(), reason.c_str());
			return nullptr;
		};
		auto* physics = world->GetPhysicsWorld();
		if(!physics) return reject("Missing physics world");
		if(!asset.Parse(root, error, physics->GetFlexSettings().GetSpacing())) return reject(error);

		if(cString::GetFilePath(asset.msMesh).empty())
			asset.msMesh = cString::SetFilePath(asset.msMesh, cString::To8Char(cString::GetFilePathW(fullPath)));
		cMeshManager* manager = world->GetResources()->GetMeshManager();
		cMesh* mesh = manager->CreateMesh(asset.msMesh);
		if(!mesh) return reject("Cannot load mesh");

		cMeshEntity* entity = physics->CreateFlexBody(name, mesh, transform, scale, asset, error);
		if(!entity)
		{
			manager->Destroy(mesh);
			return reject(error);
		}
		entity->SetUniqueID(id);
		entity->SetRenderFlagBit(eRenderableFlag_ShadowCaster, true);
		return entity;
	}
}
