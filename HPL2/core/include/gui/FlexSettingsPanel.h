// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "gui/GuiTypes.h"
#include "gui/GuiSet.h"
#include "physics/PhysicsTypes.h"

namespace hpl {
class cEngine;
class cConfigFile;
class iPhysicsWorld;
class cViewport;
class cGuiPopUpColorPicker;

// One panel for the game and Level Editor. The host owns the engine and profile.
class cFlexSettingsPanel
{
public:
	cFlexSettingsPanel(cEngine* apEngine, cConfigFile* apConfig, bool abEditor = false);
	~cFlexSettingsPanel();
	bool Open(iPhysicsWorld* apWorld = NULL);
	bool IsOpen() const { return mpSet && mpSet->IsActive(); }
	bool WantsClose() const { return mbClose || !mpSet->HasFocus(); }
	bool CancelPicker();
	void Close();

private:
	bool Create();
	void Populate(const cFlexSettings& aSettings);
	void RefreshControls();
	void RefreshPreview();
	void ShowStatus(const tWString& asText, bool abError = false);
	bool Read(cFlexSettings& aSettings);

	bool ControlsChanged(iWidget*, const cGuiMessageData&);
	kGuiCallbackDeclarationEnd(ControlsChanged);
	bool PreviewChanged(iWidget*, const cGuiMessageData&);
	kGuiCallbackDeclarationEnd(PreviewChanged);
	bool Apply(iWidget*, const cGuiMessageData&);
	kGuiCallbackDeclarationEnd(Apply);
	bool Defaults(iWidget*, const cGuiMessageData&);
	kGuiCallbackDeclarationEnd(Defaults);
	bool Dismiss(iWidget*, const cGuiMessageData&);
	kGuiCallbackDeclarationEnd(Dismiss);
	bool PickColor(iWidget*, const cGuiMessageData&);
	kGuiCallbackDeclarationEnd(PickColor);
	bool ColorPicked(iWidget*, const cGuiMessageData&);
	kGuiCallbackDeclarationEnd(ColorPicked);
	bool PickerClosed(iWidget*, const cGuiMessageData&);
	kGuiCallbackDeclarationEnd(PickerClosed);

	cViewport* mpViewport = NULL;
	cGuiSet* mpSet = NULL;
	cGuiSet* mpPreviousFocus = NULL;
	cEngine* mpEngine;
	cConfigFile* mpConfig;
	iPhysicsWorld* mpWorld = NULL;
	bool mbEditor;
	bool mbClose = false;

	cWidgetTabFrame* mpTabs;
	tWidgetVec mvFields;
	cWidgetTextBox *mpAdhesion, *mpCohesion, *mpViscosity, *mpSurfaceTension;
	cWidgetTextBox *mpGravity, *mpTimeScale, *mpRadius;
	cWidgetTextBox *mpStatic, *mpDynamic, *mpParticleFriction, *mpVorticity;
	cWidgetTextBox *mpRestRatio, *mpCollisionRatio;
	cWidgetTextBox *mpIterations, *mpSubsteps, *mpCapacity;
	cWidgetTextBox *mpSmoothing, *mpAnisotropy, *mpRoughness, *mpTurbidity;
	cWidgetCheckBox *mpAutoParticleFriction, *mpPlayerCollision;
	cWidgetCheckBox *mpSurface, *mpSSR, *mpCaustics, *mpGGX;
	cWidgetLabel *mpStatus, *mpReloadNote, *mpCapacityNote, *mpRestNote, *mpCollisionNote;
	tWString msManualParticleFriction;
	cWidgetFrame* mpSwatch;
	cGuiPopUpColorPicker* mpPicker = NULL;
	cColor mPickedColor;
};
}
