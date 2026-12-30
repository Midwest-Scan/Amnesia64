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

#include "EntityWrapperArea.h"
#include "resources/FlexConfig.h"
#include "EditorEditModeAreas.h"

#include "EditorWorld.h"
#include "EditorBaseClasses.h"
#include "EditorHelper.h"
#include "EditorAction.h"

#include "EditorSelection.h"
#include "EntityIcon.h"

#include "EditorWindowViewport.h"

#include "EditorWindowEntityEditBoxArea.h"

//------------------------------------------------------------------------------

cEntityWrapperTypeArea::cEntityWrapperTypeArea(cEditorUserClassSubType* apType) : iEntityWrapperTypeUserDefinedEntity(eEditorEntityType_Area, 
																													  _W("Area"), "Area", 
																													  apType)
{
	AddString(eAreaStr_Mesh, "Mesh", "");
	AddString(eAreaStr_Type, "AreaType", GetAreaType());

	////////////////////////////////////////
	// Set up defaults
	mColor = cColor(1,0,1,1);
	mbShowOrientation = false;
	mbDrawAsSphere = false;
	mvDefaultSize = 1;
	mbCanRotate = true;
	mScaleType = eScaleType_Normal;

	msIcon = "Area";

	/////////////////////////////////////////////////////////////////////
	// Retrieve type characteristics
	tEditorVarVec vEditorSetupVars = apType->GetEditorSetupVars();
	tString sColor, sShowOrientation, sSphere, sDefaultSize, sIcon, sAllowRotate, sAllowScale;

	for(int i=0;i<(int)vEditorSetupVars.size();++i)
	{
		iEditorVar* pVar = vEditorSetupVars[i];
		const tWString& sName = pVar->GetName();
		tString sValue = cString::To8Char(pVar->GetDefaultValue());;

		if(sName==_W("Color"))
			mColor = cString::ToColor(sValue.c_str(), mColor);

		else if(sName==_W("ShowOrientation"))
			mbShowOrientation = cString::ToBool(sValue.c_str(), mbShowOrientation);

		else if(sName==_W("Sphere"))
			mbDrawAsSphere = cString::ToBool(sValue.c_str(), mbDrawAsSphere);

		else if(sName==_W("DefaultSize"))
			mvDefaultSize = cString::ToVector3f(sValue.c_str(), mvDefaultSize);

		else if(sName==_W("AllowRotate"))
			mbCanRotate = cString::ToBool(sValue.c_str(), mbCanRotate);

		else if(sName==_W("AllowScale"))
		{
			bool bAllowScale = cString::ToBool(sValue.c_str(), true);
			mScaleType = bAllowScale? mScaleType : eScaleType_None;
		}

		else if(sName==_W("Icon"))
			msIcon = sValue==""? msIcon : sValue;
	}
}

//------------------------------------------------------------------------------

tString cEntityWrapperTypeArea::ToString()
{
	return iEntityWrapperType::ToString() + " " + GetAreaType();
}

//------------------------------------------------------------------------------

bool cEntityWrapperTypeArea::IsAppropriateType(cXmlElement* apElement)
{
	if(iEntityWrapperType::IsAppropriateType(apElement)==false)
		return false;

	return apElement->GetAttributeString("AreaType")==GetAreaType();
}

//------------------------------------------------------------------------------

const tString& cEntityWrapperTypeArea::GetAreaType()
{
	// Name is contained in parent type
	return mpUserType->GetParent()->GetName();
}

iEntityWrapperData* cEntityWrapperTypeArea::CreateSpecificData()
{
	return hplNew(cEntityWrapperDataArea,(this));
}

//------------------------------------------------------------------------------

bool cEntityWrapperDataArea::Load(cXmlElement* apElement)
{
	if(!iEntityWrapperDataUserDefinedEntity::Load(apElement)) return false;

	// Match the runtime default when an inflow omits its speed. An explicit zero stops it.
	auto* pType = static_cast<cEntityWrapperTypeArea*>(mpType);
	if(pType->GetAreaType()=="FleX")
	{
		cResourceVarsObject vars;
		vars.LoadVariables(apElement->GetFirstElement(pType->GetUserVarElementName()));
		if(vars.GetVarString("FlowBehavior", "")=="Inflow" && !vars.GetUserVariable("InitialVelocity"))
			mpClass->SetVarValue(_W("InitialVelocity"), _W("1"));
	}
	return true;
}

//------------------------------------------------------------------------------

iEntityWrapper* cEntityWrapperDataArea::CreateSpecificEntity()
{
	return hplNew( cEntityWrapperArea,(this));
}

//------------------------------------------------------------------------------
//------------------------------------------------------------------------------

cEntityWrapperDataArea::cEntityWrapperDataArea(iEntityWrapperType* apType) : iEntityWrapperDataUserDefinedEntity(apType, eUserClassDefinition_Area)
{
	cEntityWrapperTypeArea* pType = (cEntityWrapperTypeArea*)apType;
	SetName(pType->GetAreaType()+"Area");
}

//------------------------------------------------------------------------------

////////////////////////////////////////////////////////////////////////////////
// CONSTRUCTORS
////////////////////////////////////////////////////////////////////////////////

//------------------------------------------------------------------------------

cEntityWrapperArea::cEntityWrapperArea(iEntityWrapperData* apData) : iEntityWrapperUserDefinedEntity(apData)
{
	mpMesh = NULL;

	mbTypeChanged = false;
}

//------------------------------------------------------------------------------

cEntityWrapperArea::~cEntityWrapperArea()
{
	ClearFlexPreview();
}

//------------------------------------------------------------------------------

////////////////////////////////////////////////////////////////////////////////
// PUBLIC METHODS
////////////////////////////////////////////////////////////////////////////////

//------------------------------------------------------------------------------

bool cEntityWrapperArea::SetProperty(int alPropID, const tString& asX)
{
	if(iEntityWrapper::SetProperty(alPropID, asX))
		return true;

	switch(alPropID)
	{
	case eAreaStr_Mesh:
		SetMeshFile(asX);
		break;
	case eAreaStr_Type:
		break;
	default:
		return false;
	}

	return true;
}

//------------------------------------------------------------------------------

bool cEntityWrapperArea::GetProperty(int alPropID, tString& asX)
{
	if(iEntityWrapper::GetProperty(alPropID, asX))
		return true;

	switch(alPropID)
	{
	case eAreaStr_Mesh:
		asX = GetMeshFile();
		break;
	case eAreaStr_Type:
		break;
	default:
		return false;
	}

	return true;
}

//------------------------------------------------------------------------------

void cEntityWrapperArea::UpdateEntity()
{
	iEntityWrapperUserDefinedEntity::UpdateEntity();
	
	if(mpMesh)
	{
		cMatrixf mtxRT = cMath::MatrixMul(mmtxTranslate,
											mmtxRotate);
		mpMesh->SetMatrix(mtxRT);
	}
}

//------------------------------------------------------------------------------

const tString& cEntityWrapperArea::GetAreaType()
{
	return ((cEntityWrapperTypeArea*)mpType)->GetAreaType();
}

//------------------------------------------------------------------------------

void cEntityWrapperArea::SetAreaType(const tString& asX)
{
	cEditorEditModeAreas* pEditMode = (cEditorEditModeAreas*)GetEditorWorld()->GetEditor()->GetEditMode("Areas");
	
	for(int i=0;i<pEditMode->GetTypeNum(); ++i)
	{
		cEntityWrapperTypeArea* pType = (cEntityWrapperTypeArea*)pEditMode->GetType(i);
		if(pType->GetAreaType()==asX)
		{
			ClearFlexPreview();
			mpType = pType;
			iEntityWrapperData* pData = mpType->CreateData();
			pData->CopyToEntity(this, ePropCopyStep_PostEnt);
			hplDelete(pData);

			mbTypeChanged = true;

			break;
		}
	}
}

//------------------------------------------------------------------------------

bool cEntityWrapperArea::GetFlexArea(cFlexArea& aArea)
{
	if(GetAreaType()!="FleX" || !mpClass) return false;
	cEditorVarInstance* pBehavior = GetVar(_W("FlowBehavior"));
	cEditorVarInstance* pSpeed = GetVar(_W("InitialVelocity"));
	if(!pBehavior || !pSpeed || !ParseFlexFlowBehavior(cString::To8Char(pBehavior->GetValue()), aArea.mBehavior))
		return false;

	aArea.mvSize = mvScale;
	aArea.mtxTransform = cMath::MatrixMul(cMath::MatrixTranslate(mvPosition), cMath::MatrixRotate(mvRotation, eEulerRotationOrder_XYZ));
	if(!FlexConfig::ParseFloat(cString::To8Char(pSpeed->GetValue()), aArea.mfInitialVelocity, cFlexArea::MaxSpeed) &&
	   aArea.mBehavior!=eFlexFlowBehavior_Outflow)
		return false;
	return aArea.IsValid();
}

iEditorAction* cEntityWrapperArea::CreateActionSetUserVariable(const tWString& asName, const tWString& asValue)
{
	// The numeric widget enforces its bounds only on the spinner buttons.
	if(asName==_W("InitialVelocity") && GetAreaType()=="FleX")
	{
		float speed;
		const float limit = (std::numeric_limits<float>::max)();
		if(!FlexConfig::ParseFloat(cString::To8Char(asValue), speed, limit, -limit))
		{
			GetEditorWorld()->GetEditor()->SetLayoutNeedsUpdate(true);
			return NULL;
		}
		const float clamped = cMath::Clamp(speed, 0, cFlexArea::MaxSpeed);
		cFlexArea area;
		if(GetFlexArea(area) && area.mfInitialVelocity==clamped)
		{
			// Restore the displayed limit without adding an empty undo step.
			GetEditorWorld()->GetEditor()->SetLayoutNeedsUpdate(true);
			return NULL;
		}
		return iEntityWrapperUserDefinedEntity::CreateActionSetUserVariable(asName,
			cString::To16Char(FlexConfig::FormatFloat(clamped)));
	}

	iEditorAction* pChange = iEntityWrapperUserDefinedEntity::CreateActionSetUserVariable(asName, asValue);
	cFlexArea area;
	if(!pChange || asName!=_W("FlowBehavior") || !GetFlexArea(area))
		return pChange;

	// Switch defaults as one undoable change. Preserve a custom launch speed.
	tWString sSpeed;
	if(asValue==_W("Inflow") && area.mfInitialVelocity==0) sSpeed = _W("1");
	if(asValue==_W("Geometry") && area.mfInitialVelocity==1) sSpeed = _W("0");
	if(sSpeed.empty()) return pChange;

	cEditorActionCompoundAction* pAction = hplNew(cEditorActionCompoundAction, ("Set FleX flow behavior"));
	pAction->AddAction(pChange);
	pAction->AddAction(iEntityWrapperUserDefinedEntity::CreateActionSetUserVariable(_W("InitialVelocity"), sSpeed));
	return pAction;
}

void cEntityWrapperArea::GetViewportInfo(tWStringVec& avLines)
{
	cFlexArea area;
	if(!GetFlexArea(area) || area.mBehavior==eFlexFlowBehavior_Outflow) return;
	const cFlexSettings& settings = GetEditorWorld()->GetEditor()->GetEngine()->GetPhysics()->GetFlexSettings();
	const cFlexGrid grid(area, settings.GetSpacing());
	if(area.mBehavior==eFlexFlowBehavior_Geometry)
		avLines.push_back(_W("Particles: ") + std::to_wstring(grid.GetCount()) + _W(" / ") + std::to_wstring(settings.mlMaxParticles));
	else
	{
		avLines.push_back(_W("Flow rate: ") + cString::ToStringW(float(grid.GetRate(area.mfInitialVelocity)), 2, true) + _W(" particles/s"));
		avLines.push_back(_W("Solver capacity: ") + std::to_wstring(settings.mlMaxParticles));
	}
}

//------------------------------------------------------------------------------

void cEntityWrapperArea::SetMeshFile(const tString& asX)
{
	////////////////////////////////////////////
	// Try to load a mesh for the area
	cResources* pRes = GetEditorWorld()->GetEditor()->GetEngine()->GetResources();
	cMesh* pMesh = NULL;
	if(asX!="")
		pMesh = pRes->GetMeshManager()->CreateMesh(asX);

	if(pMesh==NULL && asX!="")
		return;

	////////////////////////////////////////////
	// Destroy previous entity
	msMeshFile = asX;

	cWorld* pWorld = GetEditorWorld()->GetWorld();
	if(mpMesh)
	{
		pWorld->DestroyMeshEntity(mpMesh);
		mpMesh = NULL;
	}

	if(pMesh==NULL)
		return;

	////////////////////////////////////////////
	// Create a new one using the new mesh and 
	// set it up with a custom material
	cMaterialManager* pMatMgr = pRes->GetMaterialManager();

	mpMesh = pWorld->CreateMeshEntity(msName, pMesh, false);
	mpMesh->SetVisible(false);
	for(int i=0;i<mpMesh->GetSubMeshEntityNum();++i)
	{
		cSubMeshEntity* pSubMeshEnt = mpMesh->GetSubMeshEntity(i);
		pSubMeshEnt->SetCustomMaterial(pMatMgr->CreateMaterial("editor_area_mesh.mat"));
	}

	mbEntityUpdated=true;
	UpdateEntity();
}

//------------------------------------------------------------------------------

void cEntityWrapperArea::Draw(cEditorWindowViewport* apViewport, cRendererCallbackFunctions* apFunctions, iEditorEditMode* apEditMode,
								bool abIsSelected, const cColor& aHighlightCol, const cColor& aDisabledCol)
{
	// Keep the area icon from obscuring the emitter face and its direction.
	const bool bFlex = GetAreaType()=="FleX";
	const bool bPreview = mbSelected && bFlex;
	if(mpIcon) mpIcon->SetVisible(!bPreview);
	iEntityWrapper::Draw(apViewport, apFunctions, apEditMode, abIsSelected, aHighlightCol, cColor(1,0,0,1));
	cEntityWrapperTypeArea* pType = (cEntityWrapperTypeArea*)mpType;
	
	cColor col = abIsSelected ? aHighlightCol : pType->GetColor();
	// Distinguish drains at a glance, even when another area is selected.
	cEditorVarInstance* pBehavior = bFlex && mpClass ? GetVar(_W("FlowBehavior")) : NULL;
	if(pBehavior && pBehavior->GetValue()==_W("Outflow"))
		col = abIsSelected ? cColor(1,0.65f,0.25f,1) : cColor(1,0.3f,0.12f,1);

	cMatrixf mtxRT = cMath::MatrixMul(cMath::MatrixTranslate(mvPosition), cMath::MatrixRotate(mvRotation, eEulerRotationOrder_XYZ));

	apFunctions->SetMatrix(&mtxRT);

	apFunctions->GetLowLevelGfx()->DrawLine(cVector3f(-0.05f,0,0), cVector3f(0.05f,0,0), col);
	apFunctions->GetLowLevelGfx()->DrawLine(cVector3f(0,-0.05f,0), cVector3f(0,0.05f,0), col);
	apFunctions->GetLowLevelGfx()->DrawLine(cVector3f(0,0,-0.05f), cVector3f(0,0,0.05f), col);

	cVector3f vHalfScale;
	if(pType->IsScalable())
		vHalfScale = mvScale*0.5f;
	else
		vHalfScale = pType->GetDefaultSize()*0.5f;


	if(pType->GetDrawAsSphere())
	{
		vHalfScale = vHalfScale*0.5f;
		apFunctions->GetLowLevelGfx()->DrawSphere(0, vHalfScale.x, col);
	}
	else
	{
		apFunctions->GetLowLevelGfx()->DrawBoxMinMax(vHalfScale*-1, vHalfScale, col);
	}

	if(abIsSelected && bPreview)
	{
		cFlexArea area;
		if(GetFlexArea(area))
			DrawFlexPreview(apFunctions, area);
	}
	else if(pType->GetShowOrientation())
	{
		cVector3f vLength = vHalfScale-0.1f;
		for(int i=0;i<3;++i)
		{
			cVector3f vDir = 0;
			cColor col = 0;
			vDir.v[i] = 1;
			vDir = vDir*vLength;
			col.v[i] = 1;
			apFunctions->GetLowLevelGfx()->DrawLine(0 , vDir, col);
			cEditorHelper::DrawPyramid(apFunctions, vDir, vDir+vDir*0.1f, 0.025f, col);
		}
	}

	if(mpMesh)
		mpMesh->SetVisible(mbSelected && !bFlex);

	apFunctions->SetMatrix(NULL);
}

//------------------------------------------------------------------------------

cEditorWindowEntityEditBox* cEntityWrapperArea::CreateEditBox(cEditorEditModeSelect* apEditMode)
{
	cEditorWindowEntityEditBox* pEditBox = hplNew(cEditorWindowEntityEditBoxArea,(apEditMode,this));

	return pEditBox;
}

//------------------------------------------------------------------------------

////////////////////////////////////////////////////////////////////////////////
// PROTECTED METHODS
////////////////////////////////////////////////////////////////////////////////

//------------------------------------------------------------------------------

void cEntityWrapperArea::OnSetSelected(bool abX)
{
	if(!abX) ClearFlexPreview();
}

void cEntityWrapperArea::ClearFlexPreview()
{
	if(mpFlexPreview) hplDelete(mpFlexPreview);
	mpFlexPreview = NULL;
}

static void DrawFlexArrows(cRendererCallbackFunctions* apFunctions, const cFlexArea& aArea, const cColor& aColor)
{
	// Convert pixels to local units at each face. Only perspective views
	// need the extra depth factor, which can differ across a large drain.
	const cFrustum* frustum = apFunctions->GetFrustum();
	const int height = apFunctions->GetRenderTargetSize().y;
	if(height<=0) return;
	const float pixel = 2.0f / (height * cMath::Abs(frustum->GetProjectionMatrix().m[1][1]));
	const cMatrixf view = cMath::MatrixMul(frustum->GetViewMatrix(), aArea.mtxTransform);
	const bool outflow = aArea.mBehavior==eFlexFlowBehavior_Outflow;

	auto drawArrow = [&](int axis, float sign)
	{
		cVector3f normal(0);
		normal.v[axis] = sign;
		const cVector3f face = normal * (aArea.mvSize.v[axis] * 0.5f);
		float scale = pixel;
		if(frustum->GetProjectionType()==eProjectionType_Perspective)
		{
			const float depth = -cMath::MatrixMul(view, face).z;
			if(depth < frustum->GetNearPlane()) return;
			scale *= depth;
		}

		// Keep shafts outside the box, with the tips on the faces for drains.
		const cVector3f end = face + normal * (32*scale);
		const cVector3f tip = outflow ? face : end;
		const cVector3f base = tip + normal * (outflow ? 12*scale : -12*scale);
		apFunctions->GetLowLevelGfx()->DrawLine(face, end, aColor);
		cEditorHelper::DrawPyramid(apFunctions, base, tip, 4*scale, aColor);
	};

	if(outflow)
	{
		for(int axis=0; axis<3; ++axis)
		{
			drawArrow(axis, -1);
			drawArrow(axis, 1);
		}
	}
	else
		drawArrow(2, 1); // Local +Z
}

void cEntityWrapperArea::DrawFlexPreview(cRendererCallbackFunctions* apFunctions, const cFlexArea& aArea)
{
	const float spacing = GetEditorWorld()->GetEditor()->GetEngine()->GetPhysics()->GetFlexSettings().GetSpacing();
	if(mpFlexPreview && (mvPreviewSize!=aArea.mvSize || mfPreviewSpacing!=spacing || mPreviewBehavior!=aArea.mBehavior))
		ClearFlexPreview();

	if(aArea.mBehavior==eFlexFlowBehavior_Outflow)
	{
		DrawFlexArrows(apFunctions, aArea, cColor(1,0.45f,0.12f,1));
		return;
	}

	const bool inflow = aArea.mBehavior==eFlexFlowBehavior_Inflow;
	const cColor color = inflow ? cColor(0.25f,1,0.55f,1) : cColor(0.15f,0.8f,1,1);
	DrawFlexArrows(apFunctions, aArea, color);

	if(!mpFlexPreview)
	{
		const cFlexGrid grid(aArea, spacing);
		if(!grid.GetCount()) return;

		// One cached batch of tiny crosses in local space. For very large areas
		// sample the lattice evenly, without reducing the reported particle count.
		cVector3l dots = grid.mvCount;
		while(double(dots.x)*dots.y*dots.z > 65536)
		{
			int axis = dots.x>=dots.y ? 0 : 1;
			if(dots.z>dots.v[axis]) axis = 2;
			dots.v[axis] -= dots.v[axis]/2;
		}
		const int vertices = dots.x*dots.y*dots.z*6;
		mpFlexPreview = apFunctions->GetLowLevelGfx()->CreateVertexBuffer(eVertexBufferType_Hardware,
			eVertexBufferDrawType_Line, eVertexBufferUsageType_Static, vertices, vertices);
		mpFlexPreview->CreateElementArray(eVertexBufferElement_Position, eVertexBufferElementFormat_Float, 3);
		mpFlexPreview->CreateElementArray(eVertexBufferElement_Color0, eVertexBufferElementFormat_Float, 4);
		int index = 0;
		for(int z=0; z<dots.z; ++z)
		for(int y=0; y<dots.y; ++y)
		for(int x=0; x<dots.x; ++x)
		{
			const cVector3f point = grid.GetLocalPosition(int((x+0.5)*grid.mvCount.x/dots.x),
				int((y+0.5)*grid.mvCount.y/dots.y), int((z+0.5)*grid.mvCount.z/dots.z));
			for(int axis=0; axis<3; ++axis)
			for(int sign : {-1, 1})
			{
				cVector3f vertex = point;
				vertex.v[axis] += sign*spacing*0.075f;
				mpFlexPreview->AddVertexVec3f(eVertexBufferElement_Position, vertex);
				mpFlexPreview->AddVertexColor(eVertexBufferElement_Color0, color);
				mpFlexPreview->AddIndex(index++);
			}
		}
		if(!mpFlexPreview->Compile(0))
		{
			ClearFlexPreview();
			return;
		}
		mvPreviewSize = aArea.mvSize;
		mfPreviewSpacing = spacing;
		mPreviewBehavior = aArea.mBehavior;
	}

	apFunctions->SetVertexBuffer(mpFlexPreview);
	apFunctions->DrawCurrent();
	apFunctions->SetVertexBuffer(NULL);
}

//------------------------------------------------------------------------------

cEntityIcon* cEntityWrapperArea::CreateIcon()
{
	cEntityWrapperTypeArea* pType = (cEntityWrapperTypeArea*)mpType;
	return hplNew( cEntityIcon, (this, pType->GetIcon()));

	return NULL;
}

//------------------------------------------------------------------------------
