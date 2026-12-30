// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "system/LowLevelSystem.h"
#include <NvFlex.h>
#include <windows.h>
#include <atomic>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace hpl {
namespace flex {

	// Resolve just the SDK functions we use. HPL2 is also linked into the
	// editors, which must be able to start without either FleX runtime.
	class cRuntime
	{
		HMODULE mModule = nullptr;

		// The SDK callback has no user pointer. A failed CUDA context survives
		// destruction of the last world, so keep this flag across map reloads.
		static std::atomic<bool>& CudaFailed()
		{
			static std::atomic<bool> failed(false);
			return failed;
		}

		template<class T> T Resolve(const char* asName)
		{
			return reinterpret_cast<T>(GetProcAddress(mModule, asName));
		}

		static void Report(NvFlexErrorSeverity aLevel, const char* asMessage, const char* asFile, int alLine)
		{
			// FleX 1.2 reports asynchronous CUDA failures through this callback,
			// even when the triggering API call returns a non-null pointer.
			if(asMessage && (std::strstr(asMessage, "Cuda error: 77 ") ||
							 std::strstr(asMessage, "Cuda error: 46 ")))
			{
				if(!CudaFailed().exchange(true))
					Warning("FleX: %s (%s:%d). CUDA simulation disabled until restart.\n",
						asMessage, asFile ? asFile : "", alLine);
				return;
			}
			if(aLevel == eNvFlexLogError || aLevel == eNvFlexLogWarning)
				Warning("FleX: %s (%s:%d)\n", asMessage, asFile ? asFile : "", alLine);
		}

	public:
		NvFlexLibrary* mpLibrary = nullptr;
		static bool Failed() { return CudaFailed().load(); }

#define HPL_FLEX_FUNCTIONS(X) \
		X(Init) X(Shutdown) X(GetDeviceName) X(SetSolverDescDefaults) X(CreateSolver) X(DestroySolver) \
		X(AllocBuffer) X(FreeBuffer) X(Map) X(Unmap) X(SetParams) X(SetActive) X(SetActiveCount) \
		X(SetParticles) X(SetVelocities) X(SetPhases) X(GetParticles) X(UpdateSolver) X(Flush) \
		X(GetVelocities) X(SetRigids) X(GetRigids) X(SetRestParticles) \
		X(CreateTriangleMesh) X(UpdateTriangleMesh) X(DestroyTriangleMesh) X(SetShapes)

#define HPL_FLEX_DECLARE(name) decltype(&NvFlex##name) name = nullptr;
		HPL_FLEX_FUNCTIONS(HPL_FLEX_DECLARE)
		HPL_FLEX_DECLARE(GetSmoothParticles)
		HPL_FLEX_DECLARE(GetAnisotropy)
		HPL_FLEX_DECLARE(GetDiffuseParticles)
		HPL_FLEX_DECLARE(SetDiffuseParticles)
#undef HPL_FLEX_DECLARE

		~cRuntime()
		{
			if(mpLibrary) Shutdown(mpLibrary);
			if(mModule) FreeLibrary(mModule);
		}

		bool Load()
		{
			// Select a compute backend at launch without changing the OpenGL
			// renderer. Never silently fall back when comparing the two solvers.
			wchar_t choice[16] = {};
			const DWORD length = GetEnvironmentVariableW(L"HPL_FLEX_BACKEND", choice, _countof(choice));
			const bool d3d11 = length < _countof(choice) && _wcsicmp(choice, L"d3d11") == 0;
			if(length >= _countof(choice) || (length && !d3d11 && _wcsicmp(choice, L"cuda") != 0))
			{
				Warning("FleX: invalid HPL_FLEX_BACKEND. Use cuda or d3d11.\n");
				return false;
			}
			const char* backend = d3d11 ? "D3D11" : "CUDA";

			// The working directory is the game data folder. Only load the
			// staged binaries beside this executable and OS dependencies.
			wchar_t path[32768];
			const DWORD len = GetModuleFileNameW(nullptr, path, _countof(path));
			if(!len || len >= _countof(path)) return false;
			std::wstring dll(path, len);
			dll.resize(dll.find_last_of(L'\\') + 1);
			dll += d3d11 ? L"FleX\\NvFlexReleaseD3D_x64.dll" : L"FleX\\NvFlexReleaseCUDA_x64.dll";
			mModule = LoadLibraryExW(dll.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
			if(!mModule)
			{
				Warning("Cannot load FleX %s runtime (Windows error %lu). Check the FleX folder beside the executable.\n", backend, GetLastError());
				return false;
			}

#define HPL_FLEX_RESOLVE(name) \
			if(!(name = Resolve<decltype(name)>("NvFlex" #name))) { Warning("FleX %s runtime missing NvFlex" #name "\n", backend); return false; }
			HPL_FLEX_FUNCTIONS(HPL_FLEX_RESOLVE)
#undef HPL_FLEX_RESOLVE
#undef HPL_FLEX_FUNCTIONS
			// Keep the solver usable if an older runtime lacks a rendering output.
			GetSmoothParticles = Resolve<decltype(GetSmoothParticles)>("NvFlexGetSmoothParticles");
			GetAnisotropy = Resolve<decltype(GetAnisotropy)>("NvFlexGetAnisotropy");
			GetDiffuseParticles = Resolve<decltype(GetDiffuseParticles)>("NvFlexGetDiffuseParticles");
			SetDiffuseParticles = Resolve<decltype(SetDiffuseParticles)>("NvFlexSetDiffuseParticles");
			if(!GetDiffuseParticles || !SetDiffuseParticles)
				Warning("FleX %s runtime lacks diffuse particle support. Spray and foam are disabled.\n", backend);
			// Leave the Direct3D device and context null so FleX owns them.
			NvFlexInitDesc desc = {};
			desc.computeType = d3d11 ? eNvFlexD3D11 : eNvFlexCUDA;
			mpLibrary = Init(NV_FLEX_VERSION, Report, &desc);
			if(!mpLibrary || Failed())
			{
				Warning("FleX could not initialize %s.\n", backend);
				return false;
			}
			Log("FleX 1.2 initialized on %s (%s)\n", GetDeviceName(mpLibrary), backend);
			return true;
		}

		// Physics worlds on the game thread can overlap during map changes.
		// Share the context, but give each world its own solver and buffers.
		static std::shared_ptr<cRuntime> Acquire()
		{
			if(Failed()) return nullptr;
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
			if(cRuntime::Failed()) return false;
			if(count <= mlCapacity) return true;
			if(mpBuffer) api.FreeBuffer(mpBuffer);
			mpApi = &api;
			mpBuffer = api.AllocBuffer(api.mpLibrary, count, sizeof(T), Type);
			mlCapacity = mpBuffer ? count : 0;
			return mpBuffer && !cRuntime::Failed();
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

		T* Map()
		{
			if(cRuntime::Failed()) return nullptr;
			auto* data = static_cast<T*>(mpApi->Map(mpBuffer, eNvFlexMapWait));
			if(!cRuntime::Failed()) return data;
			if(data) mpApi->Unmap(mpBuffer);
			return nullptr;
		}
		void Unmap() { mpApi->Unmap(mpBuffer); }
		NvFlexBuffer* Get() const { return mpBuffer; }
	private:
		cRuntime* mpApi = nullptr;
		NvFlexBuffer* mpBuffer = nullptr;
		int mlCapacity = 0;
	};
}
}
