// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "system/LowLevelSystem.h"
#include <NvFlex.h>
#include <windows.h>
#include <memory>
#include <string>
#include <vector>

namespace hpl {
namespace flex {

	// Resolve just the SDK functions we use. HPL2 is also linked into the
	// editors, which must be able to start without FleX or the CUDA runtime.
	class cRuntime
	{
		HMODULE mModule = nullptr;

		template<class T> T Resolve(const char* asName)
		{
			return reinterpret_cast<T>(GetProcAddress(mModule, asName));
		}

		static void Report(NvFlexErrorSeverity aLevel, const char* asMessage, const char* asFile, int alLine)
		{
			if(aLevel == eNvFlexLogError || aLevel == eNvFlexLogWarning)
				Warning("FleX: %s (%s:%d)\n", asMessage, asFile ? asFile : "", alLine);
		}

	public:
		NvFlexLibrary* mpLibrary = nullptr;

#define HPL_FLEX_FUNCTIONS(X) \
		X(Init) X(Shutdown) X(GetDeviceName) X(SetSolverDescDefaults) X(CreateSolver) X(DestroySolver) \
		X(AllocBuffer) X(FreeBuffer) X(Map) X(Unmap) X(SetParams) X(SetActive) X(SetActiveCount) \
		X(SetParticles) X(SetVelocities) X(SetPhases) X(GetParticles) X(UpdateSolver) X(Flush) \
		X(GetVelocities) X(SetRigids) X(GetRigids) \
		X(CreateTriangleMesh) X(UpdateTriangleMesh) X(DestroyTriangleMesh) X(SetShapes)

#define HPL_FLEX_DECLARE(name) decltype(&NvFlex##name) name = nullptr;
		HPL_FLEX_FUNCTIONS(HPL_FLEX_DECLARE)
		HPL_FLEX_DECLARE(GetSmoothParticles)
		HPL_FLEX_DECLARE(GetAnisotropy)
#undef HPL_FLEX_DECLARE

		~cRuntime()
		{
			if(mpLibrary) Shutdown(mpLibrary);
			if(mModule) FreeLibrary(mModule);
		}

		bool Load()
		{
			// The working directory is the game data folder. Only load the
			// staged binaries beside this executable and OS dependencies.
			wchar_t path[32768];
			const DWORD len = GetModuleFileNameW(nullptr, path, _countof(path));
			if(!len || len >= _countof(path)) return false;
			std::wstring dll(path, len);
			dll.resize(dll.find_last_of(L'\\') + 1);
			dll += L"FleX\\NvFlexReleaseCUDA_x64.dll";
			mModule = LoadLibraryExW(dll.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
			if(!mModule)
			{
				Warning("Cannot load FleX CUDA runtime (Windows error %lu). Check the FleX folder beside the executable.\n", GetLastError());
				return false;
			}

#define HPL_FLEX_RESOLVE(name) \
			if(!(name = Resolve<decltype(name)>("NvFlex" #name))) { Warning("FleX runtime missing NvFlex" #name "\n"); return false; }
			HPL_FLEX_FUNCTIONS(HPL_FLEX_RESOLVE)
#undef HPL_FLEX_RESOLVE
#undef HPL_FLEX_FUNCTIONS
			// Keep the solver usable if an older runtime lacks a rendering output.
			GetSmoothParticles = Resolve<decltype(GetSmoothParticles)>("NvFlexGetSmoothParticles");
			GetAnisotropy = Resolve<decltype(GetAnisotropy)>("NvFlexGetAnisotropy");
			NvFlexInitDesc desc = {};
			desc.computeType = eNvFlexCUDA;
			mpLibrary = Init(NV_FLEX_VERSION, Report, &desc);
			if(!mpLibrary)
			{
				Warning("FleX could not initialize CUDA.\n");
				return false;
			}
			Log("FleX 1.2 initialized on %s (CUDA)\n", GetDeviceName(mpLibrary));
			return true;
		}

		// Physics worlds on the game thread can overlap during map changes.
		// Share the context, but give each world its own solver and buffers.
		static std::shared_ptr<cRuntime> Acquire()
		{
			static std::weak_ptr<cRuntime> current;
			if(auto existing = current.lock()) return existing;
			auto runtime = std::make_shared<cRuntime>();
			if(!runtime->Load()) return nullptr;
			current = runtime;
			return runtime;
		}
	};

	// Each buffer has one element type throughout its lifetime. Host buffers
	// must be unmapped for SDK copies, including asynchronous readback.
	template<class T, NvFlexBufferType Type = eNvFlexBufferHost> class cBuffer
	{
	public:
		cBuffer() = default;
		cBuffer(const cBuffer&) = delete;
		cBuffer& operator=(const cBuffer&) = delete;
		~cBuffer() { if(mpBuffer) mpApi->FreeBuffer(mpBuffer); }

		bool Reserve(cRuntime& api, int count)
		{
			if(count <= mlCapacity) return true;
			if(mpBuffer) api.FreeBuffer(mpBuffer);
			mpApi = &api;
			mpBuffer = api.AllocBuffer(api.mpLibrary, count, sizeof(T), Type);
			mlCapacity = mpBuffer ? count : 0;
			return mpBuffer != nullptr;
		}

		bool Write(cRuntime& api, const std::vector<T>& data)
		{
			if(!Reserve(api, static_cast<int>(data.size()))) return false;
			T* dst = Map();
			if(!dst) return false;
			memcpy(dst, data.data(), data.size() * sizeof(T));
			Unmap();
			return true;
		}

		T* Map() { return static_cast<T*>(mpApi->Map(mpBuffer, eNvFlexMapWait)); }
		void Unmap() { mpApi->Unmap(mpBuffer); }
		NvFlexBuffer* Get() const { return mpBuffer; }
	private:
		cRuntime* mpApi = nullptr;
		NvFlexBuffer* mpBuffer = nullptr;
		int mlCapacity = 0;
	};
}
}
