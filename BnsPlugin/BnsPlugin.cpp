#include <pe/module.h>
#include "detours.h"
#include "BnsPlugin.h"
#include "searchers.h"
#include "Hooks.h"
#include "xorstr.hpp"
#include "BSFunctions.h"
#include "DatafileService.h"
#ifdef _DEBUG
#include <iostream>
#endif // _DEBUG
#include <thread>
#include <chrono>
#include <atomic>
#include <mutex>
#include "DatafilePluginManager.h"
#include "imgui_manager.h"
#include <functional>
#include <string.h>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")

// Global state

static gsl::span<uint8_t> data;
static pe::module* module = nullptr;
static uintptr_t handle = 0;
// Cache for all readable section spans
static std::vector<gsl::span<const uint8_t>> readable_section_spans;

static void ScannerSetup() {
#ifdef _DEBUG
	std::cout << "ScannerSetup" << std::endl;
#endif
	module = pe::get_module();
	handle = module->handle();
	const auto sections = module->segments();
	const auto it = std::ranges::find_if(sections, [](const IMAGE_SECTION_HEADER& x) {
		return x.Characteristics & IMAGE_SCN_CNT_CODE;
		});
	if (it != sections.end()) {
		data = it->as_bytes();
	}

	// Populate the cache for all readable section spans
	readable_section_spans.clear();
	for (const auto& section : sections) {
		if (section.Characteristics & IMAGE_SCN_MEM_READ) {
			readable_section_spans.push_back(section.as_bytes());
		}
	}
}

_AddInstantNotification oAddInstantNotification = nullptr;

static void InitMessaging() {
#ifdef _DEBUG
	std::cout << "InitMessaging" << std::endl;
	std::cout << "Searching AddInstantNotification" << std::endl;
#endif
	bool diffPattern = false;
	auto sAddNotif = std::search(data.begin(), data.end(), pattern_searcher(xorstr_("45 33 DB 41 8D 42 ?? 3C 02 BB 05 00 00 00 41 0F 47 DB")));
	if (sAddNotif == data.end()) {
		diffPattern = true;
		sAddNotif = std::search(data.begin(), data.end(), pattern_searcher(xorstr_("33 FF 80 BC 24 80 00 00 00 01 75 05")));
	}
	if (sAddNotif != data.end()) {
		oAddInstantNotification = module->rva_to<std::remove_pointer_t<decltype(oAddInstantNotification)>>((uintptr_t)&sAddNotif[0] - (diffPattern ? 0x13 : 0x68) - handle);
	}
#ifdef _DEBUG
	std::cout << "Searching Done" << std::endl;
	printf("Address of AddInstantNotification is %p\n", (void*)oAddInstantNotification);
	std::cout << std::endl;
#endif
}

template<typename FuncType>
uintptr_t GetFunctionPtr(const char* pattern, int offset, FuncType& originalFunction, const char* debugName) {
	auto it = std::search(data.begin(), data.end(), pattern_searcher(pattern));
	if (it != data.end()) {
		uintptr_t address = (uintptr_t)&it[0] + offset;
#ifdef _DEBUG
		printf("Address of %s is %p\n", debugName, (void*)address);
		std::cout << std::endl;
#endif
		originalFunction = module->rva_to<std::remove_pointer_t<FuncType>>(address - handle);
		return address;
	}
#ifdef _DEBUG
	printf("Failed to find %s\n", debugName);
	std::cout << std::endl;
#endif
	return 0;
}

template<typename FuncType>
uintptr_t HookFunction(const char* pattern, int offset, FuncType& originalFunction, FuncType hookFunction, const char* debugName) {
	auto it = std::search(data.begin(), data.end(), pattern_searcher(pattern));
	if (it != data.end()) {
		uintptr_t address = (uintptr_t)&it[0] + offset;
#ifdef _DEBUG
		printf("Address of %s is %p\n", debugName, (void*)address);
		std::cout << std::endl;
#endif
		originalFunction = module->rva_to<std::remove_pointer_t<FuncType>>(address - handle);
		DetourAttach(reinterpret_cast<PVOID*>(&originalFunction), hookFunction);
		return address;
	}
#ifdef _DEBUG
	printf("Failed to find %s\n", debugName);
	std::cout << std::endl;
#endif
	return 0;
}

static __int64* HookDataManager(const char* pattern, int offset2) {
	auto it = std::search(data.begin(), data.end(), pattern_searcher(pattern));
	if (it != data.end()) {
		const auto aAddress = reinterpret_cast<uintptr_t>(&it[0]);
#ifdef _DEBUG
		printf("Address of %s is %p\n", "aAddress", (void*)aAddress);
		std::cout << std::endl;
#endif
		uintptr_t offset_addr = aAddress + offset2;
#ifdef _DEBUG
		printf("Address of %s is %p\n", "offset_addr", (void*)offset_addr);
		std::cout << std::endl;
#endif
		int offset = *reinterpret_cast<unsigned int*>(offset_addr);
#ifdef _DEBUG
		printf("offset is %d\n", offset);
		std::cout << std::endl;
#endif
		uintptr_t aData_DataManager_Effect = (offset_addr + offset + 4);
		uintptr_t dataManagerOffsetAddress = aData_DataManager_Effect + 3;
		int dataManagerOffset = *reinterpret_cast<unsigned int*>(dataManagerOffsetAddress);
		uintptr_t dataManagerAddress = dataManagerOffsetAddress + dataManagerOffset + 4;
		auto dataManagerPointer = reinterpret_cast<__int64*>(dataManagerAddress);
#ifdef _DEBUG
		printf("Address of %s is %p\n", "DataManagerEffect", (void*)aData_DataManager_Effect);
		std::cout << std::endl;
#endif
		return dataManagerPointer;
	}
	return nullptr;
}

// Only searches code sections
uintptr_t FindPatternInMemory(const std::string& pattern) {
	if (pattern.empty()) return NULL;
	auto it = std::search(data.begin(), data.end(), pattern_searcher(pattern.c_str()));
	if (it != data.end()) {
		uintptr_t address = (uintptr_t)&it[0];
		return address;
	}
	return NULL;
}

// Searches all cached readable sections (including .rdata, .data, etc.) for the given pattern.
uintptr_t FindPatternInAllReadableSections(const std::string& pattern) {
	if (pattern.empty() || readable_section_spans.empty())
		return 0;

	for (const auto& section_data : readable_section_spans) {
		auto it = std::search(section_data.begin(), section_data.end(), pattern_searcher(pattern.c_str()));
		if (it != section_data.end()) {
			return (uintptr_t)&it[0];
		}
	}
	return 0;
}

void RegisterDetours(const HookFunctionParams* hooks, size_t count) {
	DetourTransactionBegin();
	DetourUpdateThread(NtCurrentThread());
	for (size_t i = 0; i < count; ++i) {
		auto& hook = hooks[i];
		HookFunction(
			hook.pattern.c_str(),
			hook.offset,
			*hook.originalFunction,
			hook.hookFunction,
			hook.debugName.c_str()
		);
	}
	DetourTransactionCommit();
}

void UnregisterDetours(const HookFunctionParams* hooks, size_t count) {
	DetourTransactionBegin();
	DetourUpdateThread(NtCurrentThread());
	for (size_t i = 0; i < count; ++i) {
		auto& hook = hooks[i];
		// Detach the hook
		DetourDetach(reinterpret_cast<PVOID*>(hook.originalFunction), hook.hookFunction);
	}
	DetourTransactionCommit();
}

static __int64* InitDetours() {
#ifdef _DEBUG
	std::cout << "InitDetours" << std::endl;
#endif

	DetourTransactionBegin();
	DetourUpdateThread(NtCurrentThread());

	auto pattern = xorstr_("0F B6 C0 85 C0 75 07 32 C0 E9 ?? 07 00 00 E8 ?? ?? ?? ?? 48 ?? ?? ?? ?? 00 00 00 48 ?? ?? ?? ?? 00 00 00 48 8B 00 48 8B ?? ?? ?? ?? 00 00 48 8B ?? ?? ?? ?? 00 00 FF 90 ?? 00 00 00 48 8B D0 48 ?? ?? ?? ??");
	auto dataManagerPtr = HookDataManager(pattern, 0xF);

	HookFunction(xorstr_("48 8B 49 14 E9 ?? ?? ?? ?? 48 81 C1 D4 01 00 00 48 8B 01 48 FF 60 18 CC"), -0x06, oFind_b8, hkFind_b8, "Find_b8");
	HookFunction(xorstr_("48 8B 49 14 E9 ?? ?? ?? ?? 48 3B 91 EC 01 00 00 73 0C 48 8B 81 D4 01 00 00 48 8B 04 D0 C3 33 C0 C3"), -0x06, oFind_b8AutoId, hkFind_b8AutoId, "Find_b8AutoId");

	GetFunctionPtr(xorstr_("48 8B 05 ?? ?? ?? ?? 48 85 C0 74 ?? 48 8B 80 ?? ?? ?? ?? C3 C3 CC CC CC CC CC CC CC CC CC CC CC 48 8B 05"), 0x00, BNSClient_GetWorld, "BNSClient_GetWorld");

	DetourTransactionCommit();
	return dataManagerPtr;
}

Present_t oPresent = nullptr;
typedef HRESULT(__stdcall* ResizeBuffers_t)(IDXGISwapChain* pSwapChain, UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT NewFormat, UINT SwapChainFlags);
ResizeBuffers_t oResizeBuffers = nullptr;

std::atomic<bool> g_runMainThreadInit{ false };
std::function<void()> g_mainThreadInitCallback;

static HRESULT __stdcall hkPresent(IDXGISwapChain* pSwapChain, UINT SyncInterval, UINT Flags)
{
	// Main-thread "tick"
	if (g_runMainThreadInit && g_mainThreadInitCallback) {
		g_mainThreadInitCallback();
		g_runMainThreadInit = false; // Only run once
	}
	ImGuiManager_OnPresent(pSwapChain, oPresent, pSwapChain, SyncInterval, Flags);
	return 0;
}

static HRESULT __stdcall hkResizeBuffers(IDXGISwapChain* pSwapChain, UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT NewFormat, UINT SwapChainFlags)
{
	// Release ImGui's render target view before resizing
	ImGuiManager_OnSwapchainResize();

	// Call the original ResizeBuffers
	return oResizeBuffers(pSwapChain, BufferCount, Width, Height, NewFormat, SwapChainFlags);
}

static std::pair<void*, void*> GetPresentAndResizeAddr()
{
	DXGI_SWAP_CHAIN_DESC sd = {};
	sd.BufferCount = 1;
	sd.BufferDesc.Width = 2;
	sd.BufferDesc.Height = 2;
	sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
	sd.OutputWindow = GetForegroundWindow();
	sd.SampleDesc.Count = 1;
	sd.Windowed = TRUE;
	sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

	ID3D11Device* pDevice = nullptr;
	ID3D11DeviceContext* pContext = nullptr;
	IDXGISwapChain* pSwapChain = nullptr;
	HRESULT hr = D3D11CreateDeviceAndSwapChain(
		nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
		D3D11_SDK_VERSION, &sd, &pSwapChain, &pDevice, nullptr, &pContext);
	if (FAILED(hr)) return { nullptr, nullptr };

	void** vtable = *(void***)(pSwapChain);
	void* addr = vtable[8];
	void* addr2 = vtable[13];
	if (pSwapChain) pSwapChain->Release();
	if (pDevice) pDevice->Release();
	if (pContext) pContext->Release();
	return { addr, addr2 };
}

static DWORD WINAPI InitImgui() {
	auto [presentAddr, resizeBuffersAddr] = GetPresentAndResizeAddr();
	if (!presentAddr)
		return 1;

	oPresent = (Present_t)presentAddr;
	oResizeBuffers = (ResizeBuffers_t)resizeBuffersAddr;

	DetourTransactionBegin();
	DetourUpdateThread(GetCurrentThread());
	DetourAttach(&(PVOID&)oPresent, hkPresent);
	DetourAttach(&(PVOID&)oResizeBuffers, hkResizeBuffers);
	DetourTransactionCommit();
	return 0;
}

static void InitDatafileService() {
	constexpr auto sleep_duration = std::chrono::milliseconds(1000);
	while (true) {
		if (g_DatafileService->CheckIfDatamanagerReady()) {
			std::this_thread::sleep_for(std::chrono::milliseconds(3000));
			// Notify main thread
			if (g_mainThreadInitCallback) {
				g_runMainThreadInit = true;
			}
			break;
		}
		std::this_thread::sleep_for(sleep_duration);
	}
}

static bool ApplyPakSigBypass()
{
	if (data.empty()) return false;

	// Match ncg-rs's BNSR contexts, including code already patched by the unpacker.
	// Locate and validate all three edits before making any memory writable.
	bool ambiguous = false;
	const auto findUnique = [&ambiguous](const char* pattern) -> uintptr_t {
		const pattern_searcher searcher(pattern);
		auto it = std::search(data.begin(), data.end(), searcher);
		if (it == data.end()) return 0;
		if (std::search(it + 1, data.end(), searcher) != data.end()) {
			ambiguous = true;
			return 0;
		}
		return reinterpret_cast<uintptr_t>(&it[0]);
	};
	const auto codeBegin = reinterpret_cast<uintptr_t>(data.data());
	const auto codeEnd = codeBegin + data.size();
	const auto inCode = [codeBegin, codeEnd](uintptr_t address, size_t size) {
		return address >= codeBegin && address <= codeEnd && size <= codeEnd - address;
	};
	const auto matchesAt = [&inCode](uintptr_t address, const char* pattern) {
		const auto bytes = compile_pattern(pattern);
		return inCode(address, bytes->size())
			&& std::equal(bytes->begin(), bytes->end(), reinterpret_cast<const uint8_t*>(address));
	};

	const auto dispatchContext = findUnique(xorstr_("48 89 6C 24 18 48 89 74 24 20 57 41 56 41 57 48 83 EC 20 4C 8B F9 E8 ?? ?? ?? ?? 4C 8B F0 48 89 44 24 48 48 8B C8 FF 15 ?? ?? ?? ?? 90 40 32 ED 41 FF 46 3C 41 8B 4E 30 83 E9 01 48 63 F9"));
	if (!dispatchContext || dispatchContext - codeBegin < 5) return false;
	const auto dispatch = dispatchContext - 5;
	const uint8_t originalEntry[] = { 0x48, 0x89, 0x5C, 0x24, 0x08 };
	const uint8_t returnEntry[] = { 0xC3, 0x90, 0x90, 0x90, 0x90 };
	if (std::memcmp(reinterpret_cast<const void*>(dispatch), originalEntry, sizeof(originalEntry)) != 0
		&& std::memcmp(reinterpret_cast<const void*>(dispatch), returnEntry, sizeof(returnEntry)) != 0)
		return false;

	// Keep the full comparison/fallthrough context; the JE displacement varies.
	const auto comparison = findUnique(xorstr_("8B F0 49 8B CE 83 E1 0F 44 8B 7C 8D D0 41 3B C7 ?? ?? ?? ?? ?? ?? 48 89 5D 98 48 8B CB FF 15 ?? ?? ?? ?? 90 48 8B 7C 24 40 49 03 BC 24 A8 00 00 00"));
	if (!comparison) return false;
	const auto branch = comparison + 16;
	const auto branchBytes = reinterpret_cast<const uint8_t*>(branch);
	int32_t displacement;
	uint8_t branchPatch[] = { 0xE9, 0, 0, 0, 0, 0x90 };
	if (branchBytes[0] == 0x0F && branchBytes[1] == 0x84) {
		std::memcpy(&displacement, branchBytes + 2, sizeof(displacement));
		// A five-byte JMP needs one more byte of displacement than the six-byte JE.
		if (displacement <= 0 || displacement == INT32_MAX) return false;
		++displacement;
	}
	else if (branchBytes[0] == 0xE9 && branchBytes[5] == 0x90) {
		std::memcpy(&displacement, branchBytes + 1, sizeof(displacement));
		if (displacement <= 1) return false;
	}
	else {
		return false;
	}
	if (!inCode(branch + 5 + displacement, 1)) return false;
	std::memcpy(branchPatch + 1, &displacement, sizeof(displacement));

	// Newer and legacy worker layouts from src/patches/bns_chunk.rs.
	const auto worker = findUnique(xorstr_("48 8B 4F 28 48 8B 01 4C 8B 43 10 FF 90 58 01 00 00 48 8B 73 18 48 8B 06 48 85 C0 75 0F 33 D2 B9 00 00 01 00 E8 ?? ?? ?? ?? 48 89 06 45 33 C0 8B 53 10 48 8B C8 E8 ?? ?? ?? ?? 8B F0 4C 8B 4F 08 4D 85 C9 74 1A 41 83 79 38 00 7E 13"));
	const auto legacyWorker = findUnique(xorstr_("48 8B 4F 28 48 8B 01 48 8B 53 18 4C 8B 43 10 48 8B 12 FF 90 58 01 00 00 48 8B 43 18 45 33 C0 8B 53 10 48 8B 08 E8 ?? ?? ?? ?? 8B F0 4C 8B 4F 08 4D 85 C9 74 1A 41 83 79 38 00 7E 13"));
	if (ambiguous || (!worker && !legacyWorker) || (worker && legacyWorker)) return false;
	const auto chunk = worker ? worker + 76 : legacyWorker + 60;
	const uint8_t originalChunk[] = { 0x48, 0x63, 0x0B, 0x49, 0x8B, 0x41, 0x30 };
	// Jump to MOV AL,1 at chunk + 12, before the signature-table index/load/compare.
	const uint8_t chunkPatch[] = { 0xE9, 0x07, 0x00, 0x00, 0x00, 0x90, 0x90 };
	if (!inCode(chunk, sizeof(chunkPatch))
		|| (std::memcmp(reinterpret_cast<const void*>(chunk), originalChunk, sizeof(originalChunk)) != 0
			&& std::memcmp(reinterpret_cast<const void*>(chunk), chunkPatch, sizeof(chunkPatch)) != 0)
		|| !matchesAt(chunk + 7, xorstr_("3B 34 88 75 07 B0 01 E9 ?? ?? ?? ?? 0F 57 C0 33 C0 0F 11 44 24 48 89 44 24 58 49 63 51 38 48 C1 E2 02 4C 8D 44 24 48 49 8B 49 30 E8 ?? ?? ?? ??")))
		return false;

	struct PendingPatch {
		uintptr_t address;
		const uint8_t* bytes;
		size_t size;
		DWORD oldProtect = 0;
		bool writable = false;
	};
	PendingPatch patches[] = {
		{ dispatch, returnEntry, sizeof(returnEntry) },
		{ branch, branchPatch, sizeof(branchPatch) },
		{ chunk, chunkPatch, sizeof(chunkPatch) }
	};
	bool success = true;
	for (auto& patch : patches) {
		if (std::memcmp(reinterpret_cast<const void*>(patch.address), patch.bytes, patch.size) == 0)
			continue;
		if (!VirtualProtect(reinterpret_cast<void*>(patch.address), patch.size, PAGE_EXECUTE_READWRITE, &patch.oldProtect)) {
			success = false;
			break;
		}
		patch.writable = true;
	}
	if (success) {
		for (const auto& patch : patches) {
			if (!patch.writable) continue;
			std::memcpy(reinterpret_cast<void*>(patch.address), patch.bytes, patch.size);
			if (!FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<const void*>(patch.address), patch.size))
				success = false;
		}
	}
	// Reverse order also restores the original protection when edits share a page.
	for (size_t i = std::size(patches); i > 0; --i) {
		auto& patch = patches[i - 1];
		DWORD ignored;
		if (patch.writable && !VirtualProtect(reinterpret_cast<void*>(patch.address), patch.size, patch.oldProtect, &ignored))
			success = false;
	}
#ifdef _DEBUG
	std::cout << "PakSigBypass (3 patches): " << (success ? "applied" : "failed") << std::endl;
#endif
	return success;
}


static void BnsPlugin_Init() {
	ScannerSetup();
	ApplyPakSigBypass();
	InitMessaging();
	const auto dataManagerPtr = InitDetours();
	g_DatafileService = std::make_unique<DatafileService>(dataManagerPtr);
	if (dataManagerPtr != nullptr) {
		g_mainThreadInitCallback = []() {
			g_DatafilePluginManager = std::make_unique<DatafilePluginManager>("datafilePlugins");
			};
		std::jthread datafileServiceInitThread(InitDatafileService);
		datafileServiceInitThread.detach();
	}
	InitImgui();
}

#include <fstream> // Include fstream for file handling

void WINAPI BnsPlugin_Main() {

#ifdef _DEBUG
#ifdef _DEBUGFILE
	FILE* file = nullptr;
	freopen_s(&file, "datafilepluginloader_output.log", "w", stdout);
#else
	AllocConsole();
	(void)freopen_s((FILE**)stdout, "CONOUT$", "w", stdout);
#endif
	std::cout << "InitNotification: BNSR.exe" << std::endl;
#endif
	static std::once_flag once;
	std::call_once(once, BnsPlugin_Init);
}
