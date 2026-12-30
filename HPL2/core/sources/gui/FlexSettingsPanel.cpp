// SPDX-License-Identifier: GPL-3.0-or-later

#include "hpl.h"
#include "gui/FlexSettingsPanel.h"
#include "resources/FlexConfig.h"

#include <locale>
#include <sstream>

using namespace hpl;

cFlexSettingsPanel::cFlexSettingsPanel(cEngine* engine, cConfigFile* config)
	: mpEngine(engine), mpConfig(config)
{
}

cFlexSettingsPanel::cFlexSettingsPanel(cEngine* engine, const tEditorApply& apply)
	: mpEngine(engine), mEditorApply(apply)
{
}

cFlexSettingsPanel::~cFlexSettingsPanel()
{
	Close();
	if(mpViewport) mpEngine->GetScene()->DestroyViewport(mpViewport);
	if(mpSet) mpEngine->GetGui()->DestroySet(mpSet);
}

bool cFlexSettingsPanel::Open(iPhysicsWorld* world)
{
	if(!mpSet && !Create()) return false;

	cGui* gui = mpEngine->GetGui();
	mpPreviousFocus = gui->GetFocusedSet();
	mbClose = false;
	mpWorld = world;
	const bool session = world && world->HasMapFlexSettings();
	Populate(mEditorApply || session ? mpEngine->GetPhysics()->GetFlexSettings(world) : FlexConfig::ReadLatest(mpConfig));
	if(mEditorApply) ShowStatus(_W("Apply updates this level. Save the map to keep changes."));
	else if(session) ShowStatus(_W("Changes apply to this map only until you exit the game."));
	else ShowStatus(_W("Apply saves all tabs to main_settings.cfg."));
	mpViewport->SetActive(true);
	mpViewport->SetVisible(true);
	mpSet->SetActive(true);
	gui->SetFocus(mpSet);
	return true;
}

void cFlexSettingsPanel::Close()
{
	if(!IsOpen()) return;
	// Popups normally finish closing during the next GUI update. Inactive sets skip it.
	if(CancelPicker()) mpSet->Update(0);

	// Finish a title-bar drag if the hotkey closes the panel before mouse-up.
	if(mpSet->GetAttentionWidget() && mpSet->GetAttentionWidget()->GetType() == eWidgetType_Window)
		mpSet->SendMessage(eGuiMessage_MouseUp,cGuiMessageData(eGuiMouseButton_Left));
	mpSet->SetFocusedWidget(NULL);
	mpSet->SetToolTipWidget(NULL);
	mpSet->ResetMouseOver();
	mpSet->SetActive(false);
	mpViewport->SetVisible(false);
	mpViewport->SetActive(false);
	if(mpSet->HasFocus()) mpEngine->GetGui()->SetFocus(mpPreviousFocus);
	mpPreviousFocus = NULL;
	mpWorld = NULL;
}

bool cFlexSettingsPanel::Create()
{
	cGui* gui = mpEngine->GetGui();
	// Use the debug toolbar's skin and pixel coordinates even when LoadDebugMenu is off.
	cGuiSkin* skin = gui->CreateSkin("gui_default.skin");
	if(!skin)
	{
		Warning("Cannot create FleX settings without gui_default.skin.\n");
		return false;
	}

	// A separate viewport also works over the inventory, journal and main menu.
	mpSet = gui->CreateSet("FlexSettings",skin);
	mpSet->SetDrawMouse(true);
	mpViewport = mpEngine->GetScene()->CreateViewport();
	mpViewport->AddGuiSet(mpSet);

	const cVector2f size(568,340);
	const cVector2f pos = (mpSet->GetVirtualSize() - size) * 0.5f;
	cWidgetWindow* panel = mpSet->CreateWidgetWindow(eWidgetWindowButtonFlag_ButtonClose,
		cVector3f(pos.x,pos.y,1),size,_W("FleX settings"));
	panel->SetCloseButtonDisablesWindow(false);
	panel->AddCallback(eGuiMessage_WindowClose,this,kGuiCallback(Dismiss));

	mpTabs = mpSet->CreateWidgetTabFrame(cVector3f(10,32,0.1f),cVector2f(548,241),_W(""),
		panel,false,false,"FlexTabs");
	auto* physics = mpTabs->AddTab(_W("Physics"));
	auto* advanced = mpTabs->AddTab(_W("Advanced"));
	auto* performance = mpTabs->AddTab(_W("Performance"));
	auto* rendering = mpTabs->AddTab(_W("Rendering"));
	auto* diffuse = mpTabs->AddTab(_W("Diffuse"));

	auto group = [&](cWidgetTab* tab, float x, const tWString& text)
	{
		return mpSet->CreateWidgetGroup(cVector3f(x,17,0.1f),cVector2f(254,182),text,tab);
	};
	auto row = [&](iWidget* parent, float y, const tWString& text, const char* name, const tWString& tip)
	{
		mpSet->CreateWidgetLabel(cVector3f(10,y+4,0.1f),cVector2f(144,18),text,parent)->SetToolTip(tip);
		auto* box = mpSet->CreateWidgetTextBox(cVector3f(156,y,0.2f),cVector2f(88,22),_W(""),
			parent,eWidgetTextBoxInputType_Normal,1,false,name);
		box->SetMaxTextLength(32);
		box->SetToolTip(tip);
		mvFields.push_back(box);
		return box;
	};
	auto check = [&](iWidget* parent, float y, const tWString& text, const char* name, const tWString& tip)
	{
		auto* box = mpSet->CreateWidgetCheckBox(cVector3f(10,y,0.1f),cVector2f(234,18),text,parent,name);
		box->SetToolTip(tip);
		return box;
	};
	auto note = [&](iWidget* parent, float y, const tWString& text)
	{
		auto* label = mpSet->CreateWidgetLabel(cVector3f(10,y,0.1f),cVector2f(234,18),text,parent);
		label->SetDefaultFontSize(cVector2f(12,12));
		return label;
	};

	auto* fluid = group(physics,10,_W("Fluid properties"));
	mpAdhesion = row(fluid,17,_W("Adhesion"),"Adhesion",
		_W("Attraction to solid surfaces (0-1)."));
	mpCohesion = row(fluid,59,_W("Cohesion"),"Cohesion",
		_W("Attraction between fluid particles (0-1)."));
	mpViscosity = row(fluid,101,_W("Viscosity"),"Viscosity",
		_W("Resistance to flow (0-100). Higher values produce thicker fluid."));
	mpSurfaceTension = row(fluid,143,_W("Surface tension"),"SurfaceTension",
		_W("Tendency to form rounded droplets (0-1)."));

	auto* motion = group(physics,276,_W("Motion and scale"));
	mpGravity = row(motion,17,_W("Gravity Y (m/s^2)"),"Gravity",
		_W("Vertical acceleration for FleX (-50 to 50). Negative values pull down."));
	mpTimeScale = row(motion,80,_W("Time scale"),"TimeScale",
		_W("FleX simulation speed (0.01-2). Use 1 for normal speed or 0 to pause."));
	mpRadius = row(motion,143,_W("Radius (m)"),"Radius",
		_W("Particle interaction radius (0.02-0.5 m). Smaller particles require more slots."));

	auto* friction = group(advanced,10,_W("Friction and flow"));
	mpStatic = row(friction,15,_W("Static friction"),"StaticFriction",
		_W("Resistance to starting a slide against a surface. Use 0 or greater."));
	mpDynamic = row(friction,46,_W("Dynamic friction"),"DynamicFriction",
		_W("Resistance while sliding against a surface. Use 0 or greater."));
	mpParticleFriction = row(friction,77,_W("Particle friction"),"ParticleFriction",
		_W("Friction between particles. Clear Auto to enter a value of 0 or greater."));
	mpAutoParticleFriction = check(friction,105,_W("Auto (10% of dynamic friction)"),"AutoParticleFriction",
		_W("Keep particle friction at one tenth of dynamic friction."));
	mpVorticity = row(friction,143,_W("Vorticity confinement"),"VorticityConfinement",
		_W("Strength of swirling motion in fluid (0-200)."));

	auto* spacing = group(advanced,276,_W("Particle spacing"));
	mpRestRatio = row(spacing,17,_W("Rest / radius"),"RestDistanceRatio",
		_W("Fluid rest distance as a fraction of particle radius (0.5-1)."));
	mpRestNote = note(spacing,47,_W(""));
	mpCollisionRatio = row(spacing,108,_W("Collision / rest"),"CollisionDistanceRatio",
		_W("Clearance from solids as a fraction of fluid rest distance (0.1-1)."));
	mpCollisionNote = note(spacing,138,_W(""));

	auto* solver = group(performance,10,_W("Solver"));
	mpIterations = row(solver,17,_W("Iterations"),"Iterations",
		_W("Constraint passes per substep (1-10). Higher values cost more GPU time."));
	mpSubsteps = row(solver,80,_W("Substeps"),"Substeps",
		_W("Steps per tick (1-10). More steps can improve fast-moving collisions."));
	mpPlayerCollision = check(solver,145,_W("Player collision"),"PlayerCollision",
		_W("Include the player in FleX collision detection."));

	auto* budget = group(performance,276,_W("Particle budget"));
	mpCapacity = row(budget,17,_W("Particle limit"),"MaxParticles",
		_W("Slots reserved for FleX particles (1-") + cString::ToStringW(cFlexSettings::ParticleLimit) + _W(")."));
	mpCapacityNote = note(budget,47,_W(""));
	mpCapacityNote->SetVisible(!mEditorApply);
	note(budget,110,_W("Spray and foam use a separate limit."));
	note(budget,132,_W("Higher limits reserve more memory."));

	auto* surface = group(rendering,10,_W("Water surface"));
	mpSurface = check(surface,13,_W("Render water surface"),"SurfaceRendering",
		_W("Draw the fluid as a continuous water surface."));
	mpSSR = check(surface,36,_W("Screen-space reflections"),"ScreenSpaceReflections",
		_W("Reflect visible scene geometry on the water."));
	mpCaustics = check(surface,59,_W("Spotlight caustics"),"Caustics",
		_W("Project refracted spotlight patterns onto submerged surfaces. GPU intensive."));
	mpGGX = check(surface,82,_W("GGX specular highlights"),"GGX",
		_W("Use the Cook-Torrance GGX model for direct reflections."));
	mpRoughness = row(surface,111,_W("Roughness (0-1)"),"SurfaceRoughness",
		_W("Higher values broaden GGX highlights and soften screen-space reflections."));
	mpTurbidity = row(surface,143,_W("Turbidity"),"Turbidity",
		_W("Additional light loss per metre. Use 0 for clear water."));

	auto* shape = group(rendering,276,_W("Shape and color"));
	mpSmoothing = row(shape,17,_W("Smoothing (0-1)"),"Smoothing",
		_W("Smooth rendered particle positions. Use 0 to disable."));
	mpAnisotropy = row(shape,59,_W("Anisotropy scale"),"AnisotropyScale",
		_W("Stretch rendered particles to follow the fluid surface. Use 0 to disable."));
	mpSet->CreateWidgetLabel(cVector3f(10,106,0.1f),cVector2f(234,18),_W("Scattering color"),shape)
		->SetToolTip(_W("Color of light scattered by turbid water."));
	auto* pick = mpSet->CreateWidgetButton(cVector3f(168,137,0.1f),cVector2f(76,22),_W("Pick..."),shape,false,"PickColor");
	pick->SetToolTip(_W("Pick scattering color"));
	pick->AddCallback(eGuiMessage_ButtonPressed,this,kGuiCallback(PickColor));
	mpSwatch = mpSet->CreateWidgetFrame(cVector3f(10,137,0.2f),cVector2f(148,22),true,shape,false,false,"ScatteringColor");
	mpSwatch->SetDrawBackground(true);
	mpSwatch->SetBackgroundZ(0);
	mpSwatch->SetToolTip(_W("Pick scattering color"));
	mpSwatch->AddCallback(eGuiMessage_MouseDown,this,kGuiCallback(PickColor));

	auto* spray = group(diffuse,10,_W("Diffuse particles"));
	mpDiffuse = check(spray,15,_W("Enable spray and foam"),"DiffuseParticles",
		_W("Generate small particles where the water splashes."));
	mpDiffuseCapacity = row(spray,46,_W("Particle limit"),"MaxDiffuseParticles",
		_W("Spray and foam limit (1-") + cString::ToStringW(cFlexSettings::DiffuseParticleLimit) +
		_W("). Rounded up to a multiple of ") + cString::ToStringW(cFlexSettings::DiffuseCapacityAlignment) + _W("."));
	mpDiffuseCapacityNote = note(spray,75,_W(""));
	mpDiffuseCapacityNote->SetVisible(!mEditorApply);
	mpDiffuseScale = row(spray,111,_W("Radius scale"),"DiffuseScale",
		_W("Drawn particle radius as a fraction of fluid rest distance (0.01-2)."));
	mpDiffuseOpacity = row(spray,143,_W("Opacity (0-1)"),"DiffuseOpacity",
		_W("Higher values make spray and foam more opaque."));

	auto* emission = group(diffuse,276,_W("Emission and motion"));
	mpDiffuseThreshold = row(emission,15,_W("Spawn threshold"),"DiffuseThreshold",
		_W("Higher values produce less spray (up to 1000000). Zero stops new spray."));
	mpDiffuseLifetime = row(emission,47,_W("Max lifetime (s)"),"DiffuseLifetime",
		_W("Lifetime in simulated seconds (0.01-30). Below one tick, spray expires before it draws."));
	mpDiffuseBuoyancy = row(emission,79,_W("Buoyancy"),"DiffuseBuoyancy",
		_W("Strength of the force opposing gravity (0-10)."));
	mpDiffuseDrag = row(emission,111,_W("Drag"),"DiffuseDrag",
		_W("How strongly particles follow the surrounding water (0-10)."));
	mpDiffuseBallistic = row(emission,143,_W("Ballistic cutoff"),"DiffuseBallistic",
		_W("Particles with fewer fluid neighbors than this fly freely (0-") +
		cString::ToStringW(cFlexSettings::MaxNeighborsPerParticle) + _W(")."));

	mpTabs->AddCallback(eGuiMessage_SelectionChange,this,kGuiCallback(ControlsChanged));
	mpAutoParticleFriction->AddCallback(eGuiMessage_CheckChange,this,kGuiCallback(ControlsChanged));
	mpDiffuse->AddCallback(eGuiMessage_CheckChange,this,kGuiCallback(ControlsChanged));
	mpDiffuseCapacity->SetForceCallBackOnEnter(true);
	mpDiffuseCapacity->AddCallback(eGuiMessage_TextBoxEnter,this,kGuiCallback(CommitDiffuseCapacity));
	for(auto* box : {mpRadius,mpRestRatio,mpCollisionRatio,mpCapacity,mpDiffuseCapacity,mpDynamic})
		box->AddCallback(eGuiMessage_TextChange,this,kGuiCallback(PreviewChanged));

	mpStatus = mpSet->CreateWidgetLabel(cVector3f(12,281,0.1f),cVector2f(544,18),_W(""),panel);
	mpReloadNote = mpSet->CreateWidgetLabel(cVector3f(96,310,0.1f),cVector2f(300,16),
		_W("Some changes will need a map reload to take effect."),panel,"ReloadNotice");
	mpReloadNote->SetTextAlign(eFontAlign_Center);
	mpReloadNote->SetDefaultFontSize(cVector2f(12,12));
	mpReloadNote->SetDefaultFontColor(cColor(0.72f,0.03f,0.03f));
	auto* defaults = mpSet->CreateWidgetButton(cVector3f(12,305,0.1f),cVector2f(84,23),_W("Defaults"),panel,false,"Defaults");
	defaults->SetToolTip(_W("Restore engine defaults on all tabs."));
	defaults->AddCallback(eGuiMessage_ButtonPressed,this,kGuiCallback(Defaults));
	auto* close = mpSet->CreateWidgetButton(cVector3f(396,305,0.1f),cVector2f(76,23),_W("Close"),panel,false,"Close");
	close->SetToolTip(_W("Discard unapplied edits on all tabs and close."));
	close->AddCallback(eGuiMessage_ButtonPressed,this,kGuiCallback(Dismiss));
	auto* apply = mpSet->CreateWidgetButton(cVector3f(480,305,0.1f),cVector2f(76,23),_W("Apply"),panel,false,"Apply");
	apply->SetToolTip(_W("Apply changes on all tabs."));
	apply->AddCallback(eGuiMessage_ButtonPressed,this,kGuiCallback(Apply));
	return true;
}

static tWString FormatValue(float value)
{
	return cString::To16Char(FlexConfig::FormatFloat(value));
}

void cFlexSettingsPanel::Populate(const cFlexSettings& s)
{
	mLoadedSettings = s;
	mpAdhesion->SetText(FormatValue(s.mfAdhesion));
	mpCohesion->SetText(FormatValue(s.mfCohesion));
	mpViscosity->SetText(FormatValue(s.mfViscosity));
	mpSurfaceTension->SetText(FormatValue(s.mfSurfaceTension));
	mpGravity->SetText(FormatValue(s.mfGravity));
	mpTimeScale->SetText(FormatValue(s.mfTimeScale));
	mpRadius->SetText(FormatValue(s.mfRadius));

	mpStatic->SetText(FormatValue(s.mfStaticFriction));
	mpDynamic->SetText(FormatValue(s.mfDynamicFriction));
	mpAutoParticleFriction->SetChecked(s.mbAutoParticleFriction,false);
	msManualParticleFriction = s.mbAutoParticleFriction ? _W("") : FormatValue(s.mfParticleFriction);
	mpParticleFriction->SetText(msManualParticleFriction);
	mpVorticity->SetText(FormatValue(s.mfVorticityConfinement));
	mpRestRatio->SetText(FormatValue(s.mfRestDistanceRatio));
	mpCollisionRatio->SetText(FormatValue(s.mfCollisionDistanceRatio));

	mpIterations->SetText(cString::ToStringW(s.mlIterations));
	mpSubsteps->SetText(cString::ToStringW(s.mlSubsteps));
	mpPlayerCollision->SetChecked(s.mbPlayerCollision,false);
	mpCapacity->SetText(cString::ToStringW(s.mlMaxParticles));

	mpSmoothing->SetText(FormatValue(s.mfSmoothing));
	mpAnisotropy->SetText(FormatValue(s.mfAnisotropyScale));
	mpRoughness->SetText(FormatValue(s.mfSurfaceRoughness));
	mpTurbidity->SetText(FormatValue(s.mfTurbidity));
	mPickedColor = cColor(s.mvScatteringColor.x,s.mvScatteringColor.y,s.mvScatteringColor.z);
	mpSwatch->SetBackGroundColor(mPickedColor);
	mpSurface->SetChecked(s.mbSurfaceRendering,false);
	mpSSR->SetChecked(s.mbScreenSpaceReflections,false);
	mpCaustics->SetChecked(s.mbCaustics,false);
	mpGGX->SetChecked(s.mbGGX,false);

	mpDiffuse->SetChecked(s.mbDiffuseParticles,false);
	mpDiffuseCapacity->SetText(cString::ToStringW(s.mlMaxDiffuseParticles));
	mpDiffuseScale->SetText(FormatValue(s.mfDiffuseScale));
	mpDiffuseOpacity->SetText(FormatValue(s.mfDiffuseOpacity));
	mpDiffuseThreshold->SetText(FormatValue(s.mfDiffuseThreshold));
	mpDiffuseLifetime->SetText(FormatValue(s.mfDiffuseLifetime));
	mpDiffuseBuoyancy->SetText(FormatValue(s.mfDiffuseBuoyancy));
	mpDiffuseDrag->SetText(FormatValue(s.mfDiffuseDrag));
	mpDiffuseBallistic->SetText(cString::ToStringW(s.mlDiffuseBallistic));
	RefreshControls();
}

void cFlexSettingsPanel::RefreshControls()
{
	mpParticleFriction->SetEnabled(!mpAutoParticleFriction->IsChecked());

	const bool diffuse = mpDiffuse->IsChecked();
	for(auto* child : mpDiffuse->GetParent()->GetChildren())
		if(child != mpDiffuse) child->SetEnabled(diffuse);
	mpDiffuseThreshold->GetParent()->SetEnabled(diffuse);

	// Limit keyboard navigation to editable fields on the current tab.
	mpSet->ClearTabOrder();
	for(auto* box : mvFields)
		if(box->IsVisible() && box->IsEnabled()) mpSet->AddToTabOrder(box);
	RefreshPreview();
}

bool cFlexSettingsPanel::ControlsChanged(iWidget* widget, const cGuiMessageData&)
{
	if(widget == mpAutoParticleFriction)
	{
		// Start with the preview unless a previous manual value was staged.
		if(mpAutoParticleFriction->IsChecked())
			msManualParticleFriction = mpParticleFriction->GetText();
		else if(!msManualParticleFriction.empty())
			mpParticleFriction->SetText(msManualParticleFriction);
		else
		{
			float value;
			if(!FlexConfig::ParseFloat(cString::To8Char(mpParticleFriction->GetText()),value))
				mpParticleFriction->SetText(FormatValue(cFlexSettings().mfParticleFriction));
		}
	}
	RefreshControls();
	return true;
}
kGuiCallbackDeclaredFuncEnd(cFlexSettingsPanel,ControlsChanged);

// Round display-only values to six significant digits, retaining tiny coefficients.
static tWString FormatPreview(float value)
{
	std::wostringstream out;
	out.imbue(std::locale::classic());
	out << value;
	return out.str();
}

void cFlexSettingsPanel::RefreshPreview()
{
	auto* world = mpWorld;
	// Invalid or incomplete inputs keep the active value for the reload comparison.
	cFlexSettings s;
	if(world) s.CopyAllocationFrom(world->GetFlexSettings());
	const bool radius = FlexConfig::ParseFloat(cString::To8Char(mpRadius->GetText()),
		s.mfRadius,cFlexSettings::MaxRadius,cFlexSettings::MinRadius);
	const bool rest = FlexConfig::ParseFloat(cString::To8Char(mpRestRatio->GetText()),
		s.mfRestDistanceRatio,1,cFlexSettings::MinRestDistanceRatio) && radius;
	const bool collision = FlexConfig::ParseFloat(cString::To8Char(mpCollisionRatio->GetText()),
		s.mfCollisionDistanceRatio,1,cFlexSettings::MinCollisionDistanceRatio) && rest;
	FlexConfig::ParseCount(cString::To8Char(mpCapacity->GetText()),s.mlMaxParticles,cFlexSettings::ParticleLimit);
	if(FlexConfig::ParseCount(cString::To8Char(mpDiffuseCapacity->GetText()),s.mlMaxDiffuseParticles,cFlexSettings::DiffuseParticleLimit))
		s.mlMaxDiffuseParticles = cFlexSettings::RoundDiffuseCapacity(s.mlMaxDiffuseParticles);

	// A saved change can still be pending when the panel is reopened.
	const auto& saved = mpEngine->GetPhysics()->GetFlexSettings(world);
	mpReloadNote->SetVisible(!mEditorApply && world && world->IsFlexAllocationLocked() &&
		(!world->GetFlexSettings().HasSameAllocation(s) || !world->GetFlexSettings().HasSameAllocation(saved)));
	mpCapacityNote->SetText(world ? _W("Current map limit   ") +
		cString::ToStringW(world->GetFlexSettings().mlMaxParticles) : _W("No map loaded."));
	mpDiffuseCapacityNote->SetText(world ? _W("Current map limit   ") +
		cString::ToStringW(world->GetFlexSettings().mlMaxDiffuseParticles) : _W("No map loaded."));
	mpRestNote->SetText(_W("Fluid rest distance   ") +
		(rest ? FormatPreview(s.GetSpacing()) + _W(" m") : _W("-")));
	mpCollisionNote->SetText(_W("Collision distance   ") +
		(collision ? FormatPreview(s.GetCollisionDistance()) + _W(" m") : _W("-")));

	if(mpAutoParticleFriction->IsChecked())
	{
		const bool valid = FlexConfig::ParseFloat(cString::To8Char(mpDynamic->GetText()),s.mfDynamicFriction);
		mpParticleFriction->SetText(valid ? FormatPreview(s.GetParticleFriction()) : _W("-"));
	}
}

bool cFlexSettingsPanel::PreviewChanged(iWidget*, const cGuiMessageData&)
{
	RefreshPreview();
	return true;
}
kGuiCallbackDeclaredFuncEnd(cFlexSettingsPanel,PreviewChanged);

bool cFlexSettingsPanel::CommitDiffuseCapacity(iWidget*, const cGuiMessageData&)
{
	// TextBoxEnter fires on Enter and focus loss. Don't rewrite partial input while typing.
	int limit;
	if(FlexConfig::ParseCount(cString::To8Char(mpDiffuseCapacity->GetText()),limit,cFlexSettings::DiffuseParticleLimit))
	{
		mpDiffuseCapacity->SetText(cString::ToStringW(cFlexSettings::RoundDiffuseCapacity(limit)));
		if(mpDiffuseCapacity->HasFocus()) mpDiffuseCapacity->SetSelectedText();
	}
	return true;
}
kGuiCallbackDeclaredFuncEnd(cFlexSettingsPanel,CommitDiffuseCapacity);

void cFlexSettingsPanel::ShowStatus(const tWString& text, bool error)
{
	mpStatus->SetDefaultFontColor(error ? cColor(0.65f,0.05f,0.05f) : cColor(0,1));
	mpStatus->SetText(text);
}

bool cFlexSettingsPanel::Read(cFlexSettings& s)
{
	bool restoreInvalid = false;
	auto invalid = [this](cWidgetTextBox* box, const tWString& message)
	{
		for(auto* parent = box->GetParent(); parent; parent = parent->GetParent())
		{
			if(parent->GetType() != eWidgetType_Tab) continue;
			mpTabs->SetTabOnTop(static_cast<cWidgetTab*>(parent));
			break;
		}
		ShowStatus(message,true);
		mpSet->SetFocusedWidget(box);
		box->SetSelectedText();
		return false;
	};
	auto number = [&](cWidgetTextBox* box, float& value, const tWString& label,
		float maximum = (std::numeric_limits<float>::max)(), float minimum = 0)
	{
		if(FlexConfig::ParseFloat(cString::To8Char(box->GetText()),value,maximum,minimum)) return true;
		if(restoreInvalid)
		{
			box->SetText(FormatValue(value));
			return true;
		}
		if(maximum == (std::numeric_limits<float>::max)())
			return invalid(box,label + _W(" must be a nonnegative number."));
		return invalid(box,label + _W(" must be between ") + FormatValue(minimum) +
			_W(" and ") + FormatValue(maximum) + _W("."));
	};
	auto count = [&](cWidgetTextBox* box, int& value, const tWString& label, int maximum, int minimum = 1)
	{
		if(FlexConfig::ParseCount(cString::To8Char(box->GetText()),value,maximum,minimum)) return true;
		if(restoreInvalid)
		{
			box->SetText(cString::ToStringW(value));
			return true;
		}
		return invalid(box,label + _W(" must be a whole number from ") + cString::ToStringW(minimum) +
			_W(" to ") + cString::ToStringW(maximum) + _W("."));
	};

	if(!number(mpAdhesion,s.mfAdhesion,_W("Adhesion"),cFlexSettings::MaxAdhesion) ||
	   !number(mpCohesion,s.mfCohesion,_W("Cohesion"),cFlexSettings::MaxCohesion) ||
	   !number(mpViscosity,s.mfViscosity,_W("Viscosity"),cFlexSettings::MaxViscosity) ||
	   !number(mpSurfaceTension,s.mfSurfaceTension,_W("Surface tension"),cFlexSettings::MaxSurfaceTension) ||
	   !number(mpGravity,s.mfGravity,_W("Gravity"),cFlexSettings::MaxGravity,-cFlexSettings::MaxGravity) ||
	   !number(mpRadius,s.mfRadius,_W("Radius"),cFlexSettings::MaxRadius,cFlexSettings::MinRadius)) return false;
	if(!FlexConfig::ParseFloat(cString::To8Char(mpTimeScale->GetText()),s.mfTimeScale,cFlexSettings::MaxTimeScale) ||
	   !cFlexSettings::IsValidTimeScale(s.mfTimeScale))
		return invalid(mpTimeScale,_W("Time scale must be 0 to pause or between 0.01 and 2."));

	s.mbAutoParticleFriction = mpAutoParticleFriction->IsChecked();
	if(!number(mpStatic,s.mfStaticFriction,_W("Static friction")) ||
	   !number(mpDynamic,s.mfDynamicFriction,_W("Dynamic friction")) ||
	   (!s.mbAutoParticleFriction && !number(mpParticleFriction,s.mfParticleFriction,_W("Particle friction"))) ||
	   !number(mpVorticity,s.mfVorticityConfinement,_W("Vorticity confinement"),cFlexSettings::MaxVorticityConfinement) ||
	   !number(mpRestRatio,s.mfRestDistanceRatio,_W("Rest distance ratio"),1,cFlexSettings::MinRestDistanceRatio) ||
	   !number(mpCollisionRatio,s.mfCollisionDistanceRatio,_W("Collision distance ratio"),1,cFlexSettings::MinCollisionDistanceRatio))
		return false;

	s.mbPlayerCollision = mpPlayerCollision->IsChecked();
	if(!count(mpIterations,s.mlIterations,_W("Iterations"),cFlexSettings::MaxIterations) ||
	   !count(mpSubsteps,s.mlSubsteps,_W("Substeps"),cFlexSettings::MaxSubsteps) ||
	   !count(mpCapacity,s.mlMaxParticles,_W("Particle limit"),cFlexSettings::ParticleLimit)) return false;

	if(!number(mpSmoothing,s.mfSmoothing,_W("Smoothing"),1) ||
	   !number(mpAnisotropy,s.mfAnisotropyScale,_W("Anisotropy scale")) ||
	   !number(mpRoughness,s.mfSurfaceRoughness,_W("Roughness"),1) ||
	   !number(mpTurbidity,s.mfTurbidity,_W("Turbidity"))) return false;
	s.mvScatteringColor = cVector3f(mPickedColor.r,mPickedColor.g,mPickedColor.b);
	s.mbSurfaceRendering = mpSurface->IsChecked();
	s.mbScreenSpaceReflections = mpSSR->IsChecked();
	s.mbCaustics = mpCaustics->IsChecked();
	s.mbGGX = mpGGX->IsChecked();

	s.mbDiffuseParticles = mpDiffuse->IsChecked();
	// An unfinished edit must not block Apply once the user disables spray.
	// Failed parses leave the last loaded or applied value intact.
	restoreInvalid = !s.mbDiffuseParticles;
	if(!count(mpDiffuseCapacity,s.mlMaxDiffuseParticles,_W("Diffuse particle limit"),cFlexSettings::DiffuseParticleLimit) ||
	   !number(mpDiffuseScale,s.mfDiffuseScale,_W("Diffuse radius ratio"),cFlexSettings::MaxDiffuseScale,cFlexSettings::MinDiffuseScale) ||
	   !number(mpDiffuseOpacity,s.mfDiffuseOpacity,_W("Opacity"),1) ||
	   !number(mpDiffuseThreshold,s.mfDiffuseThreshold,_W("Spawn threshold"),cFlexSettings::MaxDiffuseThreshold) ||
	   !number(mpDiffuseLifetime,s.mfDiffuseLifetime,_W("Max lifetime"),cFlexSettings::MaxDiffuseLifetime,cFlexSettings::MinDiffuseLifetime) ||
	   !number(mpDiffuseBuoyancy,s.mfDiffuseBuoyancy,_W("Buoyancy"),cFlexSettings::MaxDiffuseBuoyancy) ||
	   !number(mpDiffuseDrag,s.mfDiffuseDrag,_W("Drag"),cFlexSettings::MaxDiffuseDrag) ||
	   !count(mpDiffuseBallistic,s.mlDiffuseBallistic,_W("Ballistic cutoff"),cFlexSettings::MaxNeighborsPerParticle,0))
		return false;
	s.mlMaxDiffuseParticles = cFlexSettings::RoundDiffuseCapacity(s.mlMaxDiffuseParticles);
	mpDiffuseCapacity->SetText(cString::ToStringW(s.mlMaxDiffuseParticles));
	return true;
}

bool cFlexSettingsPanel::Apply(iWidget*, const cGuiMessageData&)
{
	cFlexSettings settings = mLoadedSettings;
	if(!Read(settings)) return true;

	cPhysics* physics = mpEngine->GetPhysics();
	if(mEditorApply)
	{
		if(!(settings == physics->GetFlexSettings())) mEditorApply(settings);
		ShowStatus(_W("Applied to this level. Save the map to keep changes."));
	}
	else if(mpWorld && mpWorld->HasMapFlexSettings())
	{
		if(!(settings == physics->GetFlexSettings(mpWorld))) physics->SetFlexSettings(settings, mpWorld);
		ShowStatus(_W("Applied to this map until you exit the game."));
	}
	else
	{
		if(!FlexConfig::Save(mpConfig, settings))
		{
			ShowStatus(_W("Could not save main_settings.cfg. Changes were not applied."),true);
			return true;
		}
		physics->SetFlexSettings(settings);
		ShowStatus(_W("FleX settings saved to main_settings.cfg."));
	}
	mLoadedSettings = settings;
	RefreshPreview();
	return true;
}
kGuiCallbackDeclaredFuncEnd(cFlexSettingsPanel,Apply);

bool cFlexSettingsPanel::Defaults(iWidget*, const cGuiMessageData&)
{
	Populate(cFlexSettings());
	ShowStatus(_W("Engine defaults loaded. Choose Apply to use them."));
	return true;
}
kGuiCallbackDeclaredFuncEnd(cFlexSettingsPanel,Defaults);

bool cFlexSettingsPanel::Dismiss(iWidget*, const cGuiMessageData&)
{
	// Restore focus after the GUI finishes dispatching the click.
	mbClose = true;
	return true;
}
kGuiCallbackDeclaredFuncEnd(cFlexSettingsPanel,Dismiss);

bool cFlexSettingsPanel::PickColor(iWidget* widget, const cGuiMessageData& data)
{
	if(widget == mpSwatch && data.mlVal != eGuiMouseButton_Left) return false;
	if(mpPicker) return true;

	// The modal picker takes mouse focus before the opener gets MouseLeave.
	mpSet->SetToolTipWidget(NULL);

	// The picker writes the staged color only on OK. Keep it at full precision until Apply.
	mpPicker = mpSet->CreatePopUpColorPicker(&mPickedColor,0,this,kGuiCallback(ColorPicked));
	mpPicker->SetRGBOnly();
	mpPicker->AddOnDestroyCallback(this,kGuiCallback(PickerClosed));
	return true;
}
kGuiCallbackDeclaredFuncEnd(cFlexSettingsPanel,PickColor);

bool cFlexSettingsPanel::ColorPicked(iWidget*, const cGuiMessageData&)
{
	mpSwatch->SetBackGroundColor(mPickedColor);
	ShowStatus(_W("Scattering color selected. Choose Apply to use it."));
	return true;
}
kGuiCallbackDeclaredFuncEnd(cFlexSettingsPanel,ColorPicked);

bool cFlexSettingsPanel::PickerClosed(iWidget*, const cGuiMessageData&)
{
	mpPicker = NULL;
	return true;
}
kGuiCallbackDeclaredFuncEnd(cFlexSettingsPanel,PickerClosed);

bool cFlexSettingsPanel::CancelPicker()
{
	if(!mpPicker) return false;
	mpPicker->Cancel();
	return true;
}
