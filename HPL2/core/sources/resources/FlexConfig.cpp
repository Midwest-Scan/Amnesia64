// SPDX-License-Identifier: GPL-3.0-or-later

#include "resources/FlexConfig.h"
#include "resources/ConfigFile.h"
#include "resources/XmlDocument.h"
#include "system/Platform.h"
#include "system/String.h"
#include "system/LowLevelSystem.h"

#include <locale>
#include <sstream>

namespace hpl { namespace FlexConfig
{
	// Zero is meaningful for several settings. A failed parse leaves the
	// existing value intact instead of silently turning it into zero.
	template<class T>
	static bool ParseNumber(const tString& text, T& value, T minimum, T maximum)
	{
		std::istringstream input(text);
		input.imbue(std::locale::classic());
		T parsed;
		if(!(input >> parsed) || !(input >> std::ws).eof() || !(parsed >= minimum && parsed <= maximum))
			return false;
		value = parsed;
		return true;
	}

	bool ParseCount(const tString& text, int& value, int maximum, int minimum)
	{
		return ParseNumber(text, value, minimum, maximum);
	}

	bool ParseFloat(const tString& text, float& value, float maximum, float minimum)
	{
		return ParseNumber(text, value, minimum, maximum);
	}

	tString FormatFloat(float value)
	{
		// Keep common values like 0.18 readable, increasing precision only
		// when necessary to round-trip a user-supplied value.
		std::ostringstream out;
		out.imbue(std::locale::classic());
		out << value;
		float parsed;
		const float limit = (std::numeric_limits<float>::max)();
		if(ParseNumber(out.str(), parsed, -limit, limit) && parsed == value) return out.str();
		out.str("");
		out.precision(std::numeric_limits<float>::max_digits10);
		out << value;
		return out.str();
	}

	static bool ParseBool(const tString& text, bool& value)
	{
		const tString lower = cString::ToLowerCase(text);
		if(lower == "true" || lower == "1") value = true;
		else if(lower == "false" || lower == "0") value = false;
		else return false;
		return true;
	}

	static bool ParseColor(const tString& text, cVector3f& color)
	{
		std::istringstream input(text);
		input.imbue(std::locale::classic());
		cVector3f parsed;
		tString component;
		for(float& channel : parsed.v)
			if(!(input >> component) || !ParseFloat(component, channel, 1.0f)) return false;
		if(!(input >> std::ws).eof()) return false;
		color = parsed;
		return true;
	}

	template<class Get>
	static bool ReadSettings(cFlexSettings& settings, Get get)
	{
		bool found = false;
		const auto read = [&](const char* key, auto& value, auto parse)
		{
			const tString text = get(key);
			if(text.empty()) return;
			if(parse(text, value)) found = true;
			else Warning("Invalid FleX %s '%s', keeping the fallback value.\n", key, text.c_str());
		};
		const auto bounded = [](float maximum, float minimum = 0.0f)
		{
			return [=](const tString& text, float& value) { return ParseFloat(text, value, maximum, minimum); };
		};
		const auto count = [](int maximum, int minimum = 1)
		{
			return [=](const tString& text, int& value) { return ParseCount(text, value, maximum, minimum); };
		};

		const auto nonnegative = bounded((std::numeric_limits<float>::max)());
		const auto unit = bounded(1.0f);
		// Physics
		read("Adhesion", settings.mfAdhesion, bounded(cFlexSettings::MaxAdhesion));
		read("Cohesion", settings.mfCohesion, bounded(cFlexSettings::MaxCohesion));
		read("Viscosity", settings.mfViscosity, bounded(cFlexSettings::MaxViscosity));
		read("SurfaceTension", settings.mfSurfaceTension, bounded(cFlexSettings::MaxSurfaceTension));
		read("Gravity", settings.mfGravity, bounded(cFlexSettings::MaxGravity, -cFlexSettings::MaxGravity));
		read("TimeScale", settings.mfTimeScale, [](const tString& text, float& value)
		{
			float scale;
			if(!ParseFloat(text, scale) || !cFlexSettings::IsValidTimeScale(scale)) return false;
			value = scale;
			return true;
		});
		read("Radius", settings.mfRadius, bounded(cFlexSettings::MaxRadius, cFlexSettings::MinRadius));

		// Advanced
		read("StaticFriction", settings.mfStaticFriction, nonnegative);
		read("DynamicFriction", settings.mfDynamicFriction, nonnegative);
		read("ParticleFriction", settings.mfParticleFriction, [&settings](const tString& text, float& value)
		{
			if(cString::ToLowerCase(text) == "auto")
			{
				settings.mbAutoParticleFriction = true;
				return true;
			}
			if(!ParseFloat(text, value)) return false;
			settings.mbAutoParticleFriction = false;
			return true;
		});
		read("VorticityConfinement", settings.mfVorticityConfinement, bounded(cFlexSettings::MaxVorticityConfinement));
		read("RestDistanceRatio", settings.mfRestDistanceRatio, bounded(1.0f, cFlexSettings::MinRestDistanceRatio));
		read("CollisionDistanceRatio", settings.mfCollisionDistanceRatio, bounded(1.0f, cFlexSettings::MinCollisionDistanceRatio));

		// Performance
		read("Iterations", settings.mlIterations, count(cFlexSettings::MaxIterations));
		read("Substeps", settings.mlSubsteps, count(cFlexSettings::MaxSubsteps));
		read("PlayerCollision", settings.mbPlayerCollision, ParseBool);
		read("MaxParticles", settings.mlMaxParticles, count(cFlexSettings::ParticleLimit));

		// Rendering
		read("SurfaceRendering", settings.mbSurfaceRendering, ParseBool);
		read("ScreenSpaceReflections", settings.mbScreenSpaceReflections, ParseBool);
		read("Caustics", settings.mbCaustics, ParseBool);
		read("GGX", settings.mbGGX, ParseBool);
		read("SurfaceRoughness", settings.mfSurfaceRoughness, unit);
		read("Turbidity", settings.mfTurbidity, nonnegative);
		read("Smoothing", settings.mfSmoothing, unit);
		read("AnisotropyScale", settings.mfAnisotropyScale, nonnegative);
		read("ScatteringColor", settings.mvScatteringColor, ParseColor);

		// Diffuse
		read("DiffuseParticles", settings.mbDiffuseParticles, ParseBool);
		read("MaxDiffuseParticles", settings.mlMaxDiffuseParticles, count(cFlexSettings::DiffuseParticleLimit));
		settings.mlMaxDiffuseParticles = cFlexSettings::RoundDiffuseCapacity(settings.mlMaxDiffuseParticles);
		read("DiffuseScale", settings.mfDiffuseScale, bounded(cFlexSettings::MaxDiffuseScale, cFlexSettings::MinDiffuseScale));
		read("DiffuseOpacity", settings.mfDiffuseOpacity, unit);
		read("DiffuseThreshold", settings.mfDiffuseThreshold, bounded(cFlexSettings::MaxDiffuseThreshold));
		read("DiffuseLifetime", settings.mfDiffuseLifetime, bounded(cFlexSettings::MaxDiffuseLifetime, cFlexSettings::MinDiffuseLifetime));
		read("DiffuseBuoyancy", settings.mfDiffuseBuoyancy, bounded(cFlexSettings::MaxDiffuseBuoyancy));
		read("DiffuseDrag", settings.mfDiffuseDrag, bounded(cFlexSettings::MaxDiffuseDrag));
		read("DiffuseBallistic", settings.mlDiffuseBallistic, count(cFlexSettings::MaxNeighborsPerParticle, 0));

		return found;
	}

	template<class Write>
	static void WriteSettings(const cFlexSettings& settings, Write write)
	{
		const cVector3f& color = settings.mvScatteringColor;

		// Physics
		write("Adhesion", FormatFloat(settings.mfAdhesion));
		write("Cohesion", FormatFloat(settings.mfCohesion));
		write("Viscosity", FormatFloat(settings.mfViscosity));
		write("SurfaceTension", FormatFloat(settings.mfSurfaceTension));
		write("Gravity", FormatFloat(settings.mfGravity));
		write("TimeScale", FormatFloat(settings.mfTimeScale));
		write("Radius", FormatFloat(settings.mfRadius));

		// Advanced
		write("StaticFriction", FormatFloat(settings.mfStaticFriction));
		write("DynamicFriction", FormatFloat(settings.mfDynamicFriction));
		write("ParticleFriction", settings.mbAutoParticleFriction ? "auto" : FormatFloat(settings.mfParticleFriction));
		write("VorticityConfinement", FormatFloat(settings.mfVorticityConfinement));
		write("RestDistanceRatio", FormatFloat(settings.mfRestDistanceRatio));
		write("CollisionDistanceRatio", FormatFloat(settings.mfCollisionDistanceRatio));

		// Performance
		write("Iterations", cString::ToString(settings.mlIterations));
		write("Substeps", cString::ToString(settings.mlSubsteps));
		write("PlayerCollision", settings.mbPlayerCollision ? "true" : "false");
		write("MaxParticles", cString::ToString(settings.mlMaxParticles));

		// Rendering
		write("SurfaceRendering", settings.mbSurfaceRendering ? "true" : "false");
		write("ScreenSpaceReflections", settings.mbScreenSpaceReflections ? "true" : "false");
		write("Caustics", settings.mbCaustics ? "true" : "false");
		write("GGX", settings.mbGGX ? "true" : "false");
		write("SurfaceRoughness", FormatFloat(settings.mfSurfaceRoughness));
		write("Turbidity", FormatFloat(settings.mfTurbidity));
		write("Smoothing", FormatFloat(settings.mfSmoothing));
		write("AnisotropyScale", FormatFloat(settings.mfAnisotropyScale));
		write("ScatteringColor",
			FormatFloat(color.x) + " " + FormatFloat(color.y) + " " + FormatFloat(color.z));

		// Diffuse
		write("DiffuseParticles", settings.mbDiffuseParticles ? "true" : "false");
		write("MaxDiffuseParticles", cString::ToString(cFlexSettings::RoundDiffuseCapacity(settings.mlMaxDiffuseParticles)));
		write("DiffuseScale", FormatFloat(settings.mfDiffuseScale));
		write("DiffuseOpacity", FormatFloat(settings.mfDiffuseOpacity));
		write("DiffuseThreshold", FormatFloat(settings.mfDiffuseThreshold));
		write("DiffuseLifetime", FormatFloat(settings.mfDiffuseLifetime));
		write("DiffuseBuoyancy", FormatFloat(settings.mfDiffuseBuoyancy));
		write("DiffuseDrag", FormatFloat(settings.mfDiffuseDrag));
		write("DiffuseBallistic", cString::ToString(settings.mlDiffuseBallistic));
	}

	bool LoadMap(cXmlElement* mapData, cFlexSettings& settings)
	{
		auto* flex = mapData->GetFirstElement("FleX");
		return flex && ReadSettings(settings, [flex](const char* key) { return flex->GetAttributeString(key); });
	}

	void SaveMap(cXmlElement* mapData, const cFlexSettings& settings)
	{
		auto* flex = mapData->GetFirstElement("FleX");
		if(!flex) flex = mapData->CreateChildElement("FleX");
		WriteSettings(settings, [flex](const char* key, const tString& value) { flex->SetAttributeString(key, value); });
	}

	static void Store(cConfigFile* mainConfig, const cFlexSettings& settings)
	{
		// TinyXML updates existing attributes in place. Reinsert only known
		// settings so older profiles also follow the order of the menu tabs.
		WriteSettings(settings, [mainConfig](const char* key, const tString& value)
		{
			mainConfig->RemoveAttribute("FleX", key);
			mainConfig->SetString("FleX", key, value);
		});
	}

	cFlexSettings Load(cConfigFile* mainConfig)
	{
		cFlexSettings settings;
		ReadSettings(settings, [mainConfig](const char* key) { return mainConfig->GetString("FleX", key, ""); });
		Store(mainConfig, settings);
		return settings;
	}

	cFlexSettings ReadLatest(cConfigFile* mainConfig)
	{
		const tWString& path = mainConfig->GetFileLocation();
		cConfigFile latest(path);
		if(cPlatform::FileExists(path) && latest.Load()) return Load(&latest);
		return Load(mainConfig);
	}

	bool Save(cConfigFile* mainConfig, const cFlexSettings& settings)
	{
		if(!settings.IsValid()) return false;
		const tWString& path = mainConfig->GetFileLocation();
		if(cPlatform::FileExists(path))
		{
			cConfigFile latest(path);
			if(!latest.Load()) return false;
			Store(&latest, settings);
			if(!latest.Save()) return false;
			Store(mainConfig, settings);
			return true;
		}

		// On first run, include the other defaults loaded by the host.
		const cFlexSettings previous = Load(mainConfig);
		Store(mainConfig, settings);
		if(mainConfig->Save()) return true;
		Store(mainConfig, previous);
		return false;
	}

	bool SaveMain(cConfigFile* mainConfig)
	{
		const tWString& path = mainConfig->GetFileLocation();
		if(cPlatform::FileExists(path))
		{
			cConfigFile latest(path);
			if(!latest.Load()) return false;
			Store(mainConfig, Load(&latest));
		}
		return mainConfig->Save();
	}
}}
