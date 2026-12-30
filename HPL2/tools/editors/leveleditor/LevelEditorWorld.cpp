/*
 * Copyright © 2009-2020 Frictional Games
 * 
 * This file is part of Amnesia: The Dark Descent.
 * 
 * Amnesia: The Dark Descent is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version. 

 * Amnesia: The Dark Descent is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 * 
 * You should have received a copy of the GNU General Public License
 * along with Amnesia: The Dark Descent.  If not, see <https://www.gnu.org/licenses/>.
 */

#include "LevelEditorWorld.h"

#include "../common/DirectoryHandler.h"
#include "../common/EntityWrapper.h"
#include "../common/EntityWrapperDecal.h"
#include "../common/EntityWrapperArea.h"
#include "../common/EditorWindowViewport.h"

#include "impl/FlexMesh.h"
#include "resources/EntityLoader_Flex.h"
#include "resources/FlexConfig.h"
#include <limits>

#include "../common/EditorBaseClasses.h"
#include "../common/EditorHelper.h"


//-------------------------------------------------------------------------

cLevelEditorWorld::cLevelEditorWorld(iEditorBase* apEditor) : iEditorWorld(apEditor, "Level")
{
	AddEntityCategory("StaticObjects", eEditorEntityType_StaticObject);
	AddEntityCategory("Primitives", eEditorEntityType_Primitive);
	AddEntityCategory("Decals", eEditorEntityType_Decal);
	AddEntityCategory("Entities", -1);
	AddEntityCategory("Misc", eEditorEntityType_Compound);

	AddFileIndex("StaticObjects", eEditorEntityType_StaticObject);
	AddFileIndex("Entities", eEditorEntityType_Entity);
	AddFileIndex("Decals", eEditorEntityType_Decal);
}

//-------------------------------------------------------------------------

cLevelEditorWorld::~cLevelEditorWorld()
{
	ClearStaticObjectCombos();
}

//-------------------------------------------------------------------------

bool cLevelEditorWorld::Save(iXmlDocument* apXmlDoc)
{
	if(!iEditorWorld::Save(apXmlDoc)) return false;

	// Check the full map only, never a selection export. Inflow is a rate, not
	// part of the initial allocation. Future outflow depends on the simulation.
	cEngine* engine = mpEditor->GetEngine();
	const cFlexSettings& settings = engine->GetPhysics()->GetFlexSettings();
	FlexConfig::SaveMap(GetWorldDataElement(apXmlDoc), settings);
	const float spacing = settings.GetSpacing();
	cFlexMeshCache samples(cFlexSettings::ParticleLimit, spacing);
	std::map<tString, cFlexAsset> assets;
	uint64_t geometry = 0, bodies = 0, inflowSites = 0;
	double inflow = 0;
	bool incomplete = false;
	const uint64_t limit = (std::numeric_limits<uint64_t>::max)();
	for(const auto& entry : GetEntities())
	{
		iEntityWrapper* entity = entry.second;
		if(!entity->IsActive()) continue;
		if(entity->GetTypeID()==eEditorEntityType_Area)
		{
			cEntityWrapperArea* source = static_cast<cEntityWrapperArea*>(entity);
			if(source->GetAreaType()!="FleX") continue;
			cFlexArea area;
			if(!source->GetFlexArea(area))
			{
				Warning("Cannot count invalid FleX area '%s'.\n", source->GetName().c_str());
				incomplete = true;
				continue;
			}
			const cFlexGrid grid(area, spacing);
			if(area.mBehavior==eFlexFlowBehavior_Geometry)
				geometry += (std::min)(grid.GetCount(), limit - geometry);
			else if(area.mBehavior==eFlexFlowBehavior_Inflow && area.mfInitialVelocity > 0)
			{
				inflow += grid.GetRate(area.mfInitialVelocity);
				inflowSites += (std::min)(grid.GetCount(), limit - inflowSites);
			}
		}
		else if(entity->GetTypeID()==eEditorEntityType_Entity)
		{
			const tString& file = entity->GetFilename();
			if(cString::ToLowerCase(cString::GetFileExt(file))!="flex") continue;

			// Resolve each asset once per save and reuse the runtime mesh sampler
			// for repeated instances with the same scale and expansion.
			tString error;
			auto it = assets.find(file);
			if(it==assets.end())
			{
				cFlexAsset asset;
				iXmlDocument* doc = engine->GetResources()->LoadXmlDocument(file);
				bool valid = doc && asset.Parse(doc, error, spacing);
				if(doc) engine->GetResources()->DestroyXmlDocument(doc);
				if(!valid)
				{
					Warning("Cannot count FleX asset '%s': %s.\n", file.c_str(), error.c_str());
					incomplete = true;
					continue;
				}
				it = assets.emplace(file, asset).first;
			}
			const auto& asset = it->second;
			cMesh* mesh = entity->GetMeshEntity() ? entity->GetMeshEntity()->GetMesh() : nullptr;
			if(asset.mbSoft)
			{
				const auto* soft = samples.GetSoft(mesh, entity->GetScale(), asset.mfExpansion,
					asset.mfClusterSpacing, asset.mfClusterRadius, error);
				if(soft) bodies += soft->particles.size();
			}
			else
			{
				const auto* points = samples.Get(mesh, entity->GetScale(), asset.mfExpansion, error);
				if(points) bodies += points->size();
			}
			if(!error.empty())
			{
				Warning("Cannot count FleX asset '%s': %s.\n", file.c_str(), error.c_str());
				incomplete = true;
			}
		}
	}

	const uint64_t total = geometry + (std::min)(bodies, limit - geometry);
	const uint64_t capacity = settings.mlMaxParticles;
	tWStringVec warnings;
	// Estimate a simultaneous first layer from each active inlet. Once the
	// simulation starts, drains, obstructions and emission times can vary.
	if(total > capacity || inflowSites > capacity-total)
	{
		warnings.push_back(total > capacity ? _W("FleX solver capacity exceeded") :
			_W("FleX inflows may exceed initial free space"));
		warnings.push_back(_W("Initial particles: ") + std::to_wstring(total) + _W(" / ") + std::to_wstring(settings.mlMaxParticles));
		warnings.push_back(_W("Geometry: ") + std::to_wstring(geometry) + _W("   FleX bodies: ") + std::to_wstring(bodies));
		if(inflow > 0)
		{
			warnings.push_back(_W("One layer per inflow: ") + std::to_wstring(inflowSites));
			warnings.push_back(_W("Flow rate: ") + cString::ToStringW(float(inflow), 2, true) + _W(" particles/s"));
		}
	}
	if(incomplete) warnings.push_back(_W("Incomplete FleX count. See editor log."));
	for(const tWString& line : warnings)
		Warning("%s\n", cString::To8Char(line).c_str());
	for(cEditorWindowViewport* viewport : mpEditor->GetViewports())
		viewport->ShowWarnings(warnings);
	return true;
}

//-------------------------------------------------------------------------

cXmlElement* cLevelEditorWorld::GetWorldDataElement(iXmlDocument* apXmlDoc)
{
	return apXmlDoc->GetFirstElement("MapData");
}

//-------------------------------------------------------------------------

void cLevelEditorWorld::LoadWorldData(cXmlElement* mapData)
{
	iEditorWorld::LoadWorldData(mapData);
	// A legacy level starts from engine defaults, independent of the designer's profile.
	cFlexSettings settings;
	FlexConfig::LoadMap(mapData, settings);
	mpEditor->GetEngine()->GetPhysics()->SetFlexSettings(settings);
}

//-------------------------------------------------------------------------

cXmlElement* cLevelEditorWorld::GetWorldObjectsElement(cXmlElement* apWorldDataElement)
{
	return apWorldDataElement->GetFirstElement("MapContents");
}

//-------------------------------------------------------------------------

void cLevelEditorWorld::LoadWorldObjects(cXmlElement* apWorldObjectsElement)
{
	iEditorWorld::LoadWorldObjects(apWorldObjectsElement);

	cXmlElement* pMapData = apWorldObjectsElement->GetParent()->ToElement();

	//////////////////////////////////////////////////////
	// Load skybox params
	SetSkyboxActive(pMapData->GetAttributeBool("SkyBoxActive", false));
	SetSkyboxTexture(pMapData->GetAttributeString("SkyBoxTexture"));
	SetSkyboxColor(pMapData->GetAttributeColor("SkyBoxColor", cColor(1)));

	//////////////////////////////////////////////////////
	// Load global fog params
	SetFogActive(pMapData->GetAttributeBool("FogActive", false));
	SetFogCulling(pMapData->GetAttributeBool("FogCulling", true));
	SetFogStart(pMapData->GetAttributeFloat("FogStart", 0));
	SetFogEnd(pMapData->GetAttributeFloat("FogEnd", 20));
	SetFogFalloffExp(pMapData->GetAttributeFloat("FogFalloffExp", 1));
	SetFogColor(pMapData->GetAttributeColor("FogColor", cColor(1)));

	//////////////////////////////////////////////////////
	// Load global Max triangles per decal
	cEntityWrapperTypeDecal::SetGlobalMaxTriangles(pMapData->GetAttributeInt("GlobalDecalMaxTris", cEntityWrapperTypeDecal::GetGlobalMaxTriangles()));

	//////////////////////////////////////////////////////
	// Load static object combos
	int lMaxComboID = -1;
	cXmlElement* pXmlCombos = apWorldObjectsElement->GetFirstElement("StaticObjectCombos");
	if(pXmlCombos)
	{
		cXmlNodeListIterator it = pXmlCombos->GetChildIterator();
		while(it.HasNext())
		{
			cXmlElement* pXmlCombo = it.Next()->ToElement();

			cLevelEditorStaticObjectCombo* pCombo = CreateStaticObjectCombo(-1);
			if(pCombo->Load(pXmlCombo))
			{
				AddStaticObjectCombo(pCombo);

				if(lMaxComboID<pCombo->GetID())
					lMaxComboID = pCombo->GetID();
			}
		}
	}
	mlComboID = lMaxComboID+1;
}

//-------------------------------------------------------------------------

cXmlElement* cLevelEditorWorld::CreateWorldDataElement(iXmlDocument* apXmlDoc)
{
	return apXmlDoc->CreateChildElement("MapData");
}

//-------------------------------------------------------------------------

cXmlElement* cLevelEditorWorld::CreateWorldObjectsElement(cXmlElement* apWorldDataElement)
{

	return apWorldDataElement->CreateChildElement("MapContents");
}

//-------------------------------------------------------------------------

void cLevelEditorWorld::SaveWorldObjects(cXmlElement* apWorldObjectsElement, tEntityWrapperList& alstEnts)
{
	iEditorWorld::SaveWorldObjects(apWorldObjectsElement, alstEnts);

	//////////////////////////////////////////////////////
	// Save skybox params
	cXmlElement* pMapData = apWorldObjectsElement->GetParent()->ToElement();
	pMapData->SetAttributeBool("SkyBoxActive", GetSkyboxActive());
	pMapData->SetAttributeString("SkyBoxTexture", cString::To8Char(mpEditor->GetPathRelToWD(GetSkyboxTexture())));
	pMapData->SetAttributeColor("SkyBoxColor", GetSkyboxColor());

	//////////////////////////////////////////////////////
	// Save global fog params
	pMapData->SetAttributeBool("FogActive", GetFogActive());
	pMapData->SetAttributeBool("FogCulling", GetFogCulling());
	pMapData->SetAttributeFloat("FogStart", GetFogStart());
	pMapData->SetAttributeFloat("FogEnd", GetFogEnd());
	pMapData->SetAttributeFloat("FogFalloffExp", GetFogFalloffExp());
	pMapData->SetAttributeColor("FogColor", GetFogColor());

	//////////////////////////////////////////////////////
	// Save global Decal params
	pMapData->SetAttributeInt("GlobalDecalMaxTris", cEntityWrapperTypeDecal::GetGlobalMaxTriangles());

	////////////////////////////////////////////////////////
	// Save Static object Combinations
	cXmlElement* pXmlCombos = apWorldObjectsElement->CreateChildElement("StaticObjectCombos");
	tStaticObjectComboList::const_iterator itCombos = mlstStaticObjectCombos.begin();
	for(;itCombos!=mlstStaticObjectCombos.end();++itCombos)
	{
		cLevelEditorStaticObjectCombo* pCombo = *itCombos;

		pCombo->Save(pXmlCombos);
	}
}

//-------------------------------------------------------------------------
//-------------------------------------------------------------------------
//-------------------------------------------------------------------------


//-------------------------------------------------------------------------

void cLevelEditorWorld::Reset()
{
	iEditorWorld::Reset();
	mpEditor->GetEngine()->GetPhysics()->SetFlexSettings(cFlexSettings());

	mlComboID = 0;
	ClearStaticObjectCombos();
}

//-------------------------------------------------------------------------

cLevelEditorStaticObjectCombo* cLevelEditorWorld::CreateStaticObjectCombo(int alComboID)
{
	if(GetStaticObjectCombo(alComboID)!=NULL)
		return NULL;

	cLevelEditorStaticObjectCombo* pCombo = hplNew(cLevelEditorStaticObjectCombo,(this, alComboID));

	return pCombo;
}

//-------------------------------------------------------------------------

bool cLevelEditorWorld::AddStaticObjectCombo(cLevelEditorStaticObjectCombo* apCombo)
{
	if(apCombo && GetStaticObjectCombo(apCombo->GetID())==NULL)
	{
		mlstStaticObjectCombos.push_back(apCombo);
		return true;
	}

	return false;
}

//-------------------------------------------------------------------------

void cLevelEditorWorld::RemoveStaticObjectCombo(int alID)
{
	cLevelEditorStaticObjectCombo* pCombo = GetStaticObjectCombo(alID);

	if(pCombo)
	{
		mlstStaticObjectCombos.remove(pCombo);
		hplDelete(pCombo);
	}
}

//-------------------------------------------------------------------------

void cLevelEditorWorld::ClearStaticObjectCombos()
{
	STLDeleteAll(mlstStaticObjectCombos);
}

//-------------------------------------------------------------------------

cLevelEditorStaticObjectCombo* cLevelEditorWorld::GetStaticObjectCombo(int alComboID)
{
	tStaticObjectComboListIt it = mlstStaticObjectCombos.begin();
	for(;it!=mlstStaticObjectCombos.end();++it)
	{
		cLevelEditorStaticObjectCombo* pCombo = *it;
		if(pCombo->GetID() == alComboID)
			return pCombo;
	}

	return NULL;
}

//-------------------------------------------------------------------------

int cLevelEditorWorld::GetStaticObjectComboNum() 
{ 
	return (int)mlstStaticObjectCombos.size(); 
}

//-------------------------------------------------------------------------

void cLevelEditorWorld::CreateDataCallback(iEntityWrapperData* apData)
{
	apData->SetExtData(hplNew(cLevelEditorEntityExtData,()));
}

//-------------------------------------------------------------------------

void cLevelEditorWorld::CopyDataFromEntityCallback(iEntityWrapperData* apData, iEntityWrapper* apEnt)
{
	cLevelEditorEntityExtData* pDataExtData = (cLevelEditorEntityExtData*)apData->GetExtData();
	cLevelEditorEntityExtData* pEntExtData = (cLevelEditorEntityExtData*)apEnt->GetEntityExtData();
	if(pEntExtData==NULL)
		return;

	pDataExtData->mlComboID = pEntExtData->mlComboID;
	pDataExtData->mlGroupID = pEntExtData->mlGroupID;
}

//-------------------------------------------------------------------------

void cLevelEditorWorld::CopyDataToEntityCallback(iEntityWrapperData* apData, iEntityWrapper* apEnt, int alCopyStep)
{
	if(alCopyStep == ePropCopyStep_PostDeployAll)
	{
		void* pData = apEnt->GetEntityExtData();
		if(pData)
		{
			hplDelete(pData);
			apEnt->SetEntityExtData(NULL);
		}

		cLevelEditorEntityExtData* pExtData = (cLevelEditorEntityExtData*)apData->GetExtData();
		cLevelEditorEntityExtData* pCopyExtData = hplNew(cLevelEditorEntityExtData,());

		pCopyExtData->mlComboID = pExtData->mlComboID;
		pCopyExtData->mlGroupID = pExtData->mlGroupID;

		apEnt->SetEntityExtData(pCopyExtData);

		cLevelEditorStaticObjectCombo* pCombo = GetStaticObjectCombo(pExtData->mlComboID);
		if(pCombo)
			pCombo->AddObject(apEnt);
	}
}

//-------------------------------------------------------------------------

void cLevelEditorWorld::DestroyDataCallback(iEntityWrapperData* apData)
{
	cLevelEditorEntityExtData* pDataExtData = (cLevelEditorEntityExtData*)apData->GetExtData();
	if(pDataExtData)
		hplDelete(pDataExtData);
}

//-------------------------------------------------------------------------

void cLevelEditorWorld::SaveDataCallback(iEntityWrapperData* apData, cXmlElement* apElement)
{
	cLevelEditorEntityExtData* pDataExtData = (cLevelEditorEntityExtData*)apData->GetExtData();
	if(pDataExtData)
	{
		apElement->SetAttributeInt("Group", pDataExtData->mlGroupID);
	}
}

//-------------------------------------------------------------------------

void cLevelEditorWorld::LoadDataCallback(iEntityWrapperData* apData, cXmlElement* apElement)
{
	cLevelEditorEntityExtData* pDataExtData = (cLevelEditorEntityExtData*)apData->GetExtData();
	if(pDataExtData)
	{
		pDataExtData->mlGroupID = apElement->GetAttributeInt("Group", 0);
	}
}

//-------------------------------------------------------------------------

void cLevelEditorWorld::DestroyEntityWrapperCallback(iEntityWrapper* apEnt)
{
	cLevelEditorEntityExtData* pExtData = (cLevelEditorEntityExtData*)apEnt->GetEntityExtData();
	if(pExtData)
	{
		cLevelEditorStaticObjectCombo* pCombo = GetStaticObjectCombo(pExtData->mlComboID);
		if(pCombo) pCombo->RemoveObject(apEnt);

		hplDelete(pExtData);
	}
}

//-------------------------------------------------------------------------
//-------------------------------------------------------------------------
