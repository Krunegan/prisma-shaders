// SPDX-FileCopyrightText: 2026 Flay Krunegan
// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/platform/platform.hpp"
#include "core/core.hpp"
#include "common/log.hpp"
#include "common/util.hpp"

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <string_view>
#include <vector>

namespace prisma::platform {

static const char *dll_name(Library library)
{
	switch (library) {
	case Library::sdl: return "SDL2.dll";
	case Library::gl: return "opengl32.dll";
	case Library::zstd: return "libzstd.dll";
	case Library::zlib: return "zlib1.dll";
	}
	return "";
}

// The import descriptor of luanti.exe for `dll`, or null
static IMAGE_IMPORT_DESCRIPTOR *imports_of(HMODULE exe, const char *dll)
{
	auto base = reinterpret_cast<BYTE *>(exe);
	auto dos = reinterpret_cast<IMAGE_DOS_HEADER *>(base);
	auto nt = reinterpret_cast<IMAGE_NT_HEADERS *>(base + dos->e_lfanew);
	const IMAGE_DATA_DIRECTORY &dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
	if (!dir.VirtualAddress)
		return nullptr;
	for (auto d = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR *>(base + dir.VirtualAddress); d->Name; d++)
		if (_stricmp(reinterpret_cast<const char *>(base + d->Name), dll) == 0)
			return d;
	return nullptr;
}

// The game's import table slot for `symbol` of `dll`, or null
static void **import_slot(const char *dll, const char *symbol)
{
	HMODULE exe = GetModuleHandleW(nullptr);
	IMAGE_IMPORT_DESCRIPTOR *d = imports_of(exe, dll);
	if (!d)
		return nullptr;
	auto base = reinterpret_cast<BYTE *>(exe);
	auto slots = reinterpret_cast<IMAGE_THUNK_DATA *>(base + d->FirstThunk);
	if (d->OriginalFirstThunk) {
		// The names, in a table parallel to the addresses
		auto names = reinterpret_cast<IMAGE_THUNK_DATA *>(base + d->OriginalFirstThunk);
		for (int i = 0; names[i].u1.AddressOfData; i++) {
			if (IMAGE_SNAP_BY_ORDINAL(names[i].u1.Ordinal))
				continue;
			auto by_name = reinterpret_cast<IMAGE_IMPORT_BY_NAME *>(base + names[i].u1.AddressOfData);
			if (std::strcmp(reinterpret_cast<const char *>(by_name->Name), symbol) == 0)
				return reinterpret_cast<void **>(&slots[i].u1.Function);
		}
		return nullptr;
	}
	// No names left: look for the address the loader put there
	HMODULE module = GetModuleHandleA(dll);
	void *real = module ? reinterpret_cast<void *>(GetProcAddress(module, symbol)) : nullptr;
	if (!real)
		return nullptr;
	for (int i = 0; slots[i].u1.Function; i++)
		if (reinterpret_cast<void *>(slots[i].u1.Function) == real)
			return reinterpret_cast<void **>(&slots[i].u1.Function);
	return nullptr;
}

bool interpose(Interpose *list, int count)
{
	bool ok = true;
	for (int i = 0; i < count; i++) {
		Interpose &e = list[i];
		const char *dll = dll_name(e.library);
		void **slot = import_slot(dll, e.symbol);
		if (!slot) {
			if (e.required) {
				log::error("luanti.exe does not import %s!%s: can't hook it", dll, e.symbol);
				ok = false;
			}
			continue;
		}
		DWORD protect = 0;
		if (!VirtualProtect(slot, sizeof(void *), PAGE_READWRITE, &protect)) {
			log::error("Can't write the import %s!%s", dll, e.symbol);
			ok = false;
			continue;
		}
		*e.original = *slot;
		*slot = e.detour;
		VirtualProtect(slot, sizeof(void *), protect, &protect);
	}
	return ok;
}

void *library_symbol(Library library, const char *symbol)
{
	HMODULE module = GetModuleHandleA(dll_name(library));
	return module ? reinterpret_cast<void *>(GetProcAddress(module, symbol)) : nullptr;
}

static IMAGE_NT_HEADERS *headers_of(HMODULE exe)
{
	auto base = reinterpret_cast<BYTE *>(exe);
	return reinterpret_cast<IMAGE_NT_HEADERS *>(base + reinterpret_cast<IMAGE_DOS_HEADER *>(base)->e_lfanew);
}

// The symbols are only in the file, not in memory
bool find_symbols(Symbol *list, int count)
{
	HMODULE exe = GetModuleHandleW(nullptr);
	const IMAGE_NT_HEADERS *nt = headers_of(exe);
	const DWORD at = nt->FileHeader.PointerToSymbolTable, entries = nt->FileHeader.NumberOfSymbols;
	if (!at || !entries || entries > 4000000)
		return false;
	wchar_t path[MAX_PATH * 4];
	const DWORD length = GetModuleFileNameW(exe, path, (DWORD)std::size(path));
	if (!length || length >= std::size(path))
		return false;
	std::ifstream in(std::filesystem::path(path), std::ios::binary);
	constexpr size_t k_entry = 18; // sizeof(IMAGE_SYMBOL), which has no padding in the file
	std::vector<char> table((size_t)entries * k_entry);
	in.seekg(at);
	if (!in.read(table.data(), (std::streamsize)table.size()))
		return false;
	uint32_t names_size = 0;
	if (!in.read(reinterpret_cast<char *>(&names_size), 4) || names_size < 4 || names_size > (256u << 20))
		return false;
	std::vector<char> names(names_size + 1, '\0');
	in.read(names.data() + 4, names_size - 4);

	const IMAGE_SECTION_HEADER *sections = IMAGE_FIRST_SECTION(nt);
	struct Found {
		int section = 0;
		uint32_t value = 0, next = UINT32_MAX;
	};
	std::vector<Found> found((size_t)count);
	auto each = [&](auto &&visit) {
		for (DWORD i = 0; i < entries; i++) {
			const char *e = table.data() + (size_t)i * k_entry;
			uint32_t zero, offset, value;
			int16_t section;
			std::memcpy(&zero, e, 4);
			std::memcpy(&offset, e + 4, 4);
			std::memcpy(&value, e + 8, 4);
			std::memcpy(&section, e + 12, 2);
			std::string_view name = zero ? std::string_view(e, strnlen(e, 8)) :
				offset < names_size ? std::string_view(names.data() + offset) : std::string_view();
			if (section > 0 && section <= nt->FileHeader.NumberOfSections)
				visit(name, (int)section, value);
			i += (unsigned char)e[17]; // auxiliary entries
		}
	};
	each([&](std::string_view name, int section, uint32_t value) {
		for (int k = 0; k < count; k++)
			if (name == list[k].name)
				found[(size_t)k] = {section, value, UINT32_MAX};
	});
	each([&](std::string_view, int section, uint32_t value) {
		for (Found &f : found)
			if (f.section == section && value > f.value)
				f.next = std::min(f.next, value);
	});
	bool all = true;
	for (int k = 0; k < count; k++) {
		const Found &f = found[(size_t)k];
		if (!f.section) {
			all = false;
			continue;
		}
		const IMAGE_SECTION_HEADER &s = sections[f.section - 1];
		list[k].address = reinterpret_cast<BYTE *>(exe) + s.VirtualAddress + f.value;
		list[k].size = std::min(f.next, (uint32_t)s.Misc.VirtualSize) - f.value;
	}
	return all;
}

static bool write_memory(void *at, const void *bytes, size_t size, DWORD protect)
{
	DWORD before = 0;
	if (!VirtualProtect(at, size, protect, &before))
		return false;
	std::memcpy(at, bytes, size);
	VirtualProtect(at, size, before, &before);
	return true;
}

bool redirect_entry(const Symbol &table, void *function, void *detour)
{
	auto entries = static_cast<void **>(table.address);
	if (!entries || !function)
		return false;
	for (size_t i = 0; i < table.size / sizeof(void *); i++)
		if (entries[i] == function)
			return write_memory(&entries[i], &detour, sizeof detour, PAGE_READWRITE);
	return false;
}

bool redirect_calls(void *function, void *detour, int expected)
{
	HMODULE exe = GetModuleHandleW(nullptr);
	auto base = reinterpret_cast<BYTE *>(exe);
	const IMAGE_NT_HEADERS *nt = headers_of(exe);
	const IMAGE_SECTION_HEADER *sections = IMAGE_FIRST_SECTION(nt);
	std::vector<BYTE *> calls;
	for (int i = 0; i < nt->FileHeader.NumberOfSections; i++) {
		const IMAGE_SECTION_HEADER &s = sections[i];
		if (!(s.Characteristics & IMAGE_SCN_CNT_CODE) || s.Misc.VirtualSize < 5)
			continue;
		BYTE *at = base + s.VirtualAddress, *end = at + s.Misc.VirtualSize - 4;
		while (at < end && (at = static_cast<BYTE *>(std::memchr(at, 0xE8, (size_t)(end - at))))) {
			int32_t distance;
			std::memcpy(&distance, at + 1, 4);
			if (at + 5 + distance == function)
				calls.push_back(at);
			at++;
		}
	}
	if ((int)calls.size() != expected)
		return false;
	// A call reaches 2 GB: through a jump near the program
	SYSTEM_INFO info;
	GetSystemInfo(&info);
	BYTE *jump = nullptr;
	const size_t step = info.dwAllocationGranularity;
	BYTE *const after = base + (nt->OptionalHeader.SizeOfImage + step - 1) / step * step;
	for (size_t i = 0; i < 16000 && !jump; i++)
		jump = static_cast<BYTE *>(VirtualAlloc(after + i * step, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
	if (!jump)
		return false;
	const BYTE code[6] = {0xFF, 0x25, 0, 0, 0, 0}; // jmp [rip]
	std::memcpy(jump, code, sizeof code);
	std::memcpy(jump + sizeof code, &detour, sizeof detour);
	DWORD before = 0;
	if (!VirtualProtect(jump, 4096, PAGE_EXECUTE_READ, &before))
		return false;
	for (BYTE *call : calls) {
		const int32_t distance = (int32_t)(jump - (call + 5));
		if (!write_memory(call + 1, &distance, 4, PAGE_EXECUTE_READWRITE))
			return false;
		FlushInstructionCache(GetCurrentProcess(), call, 5);
	}
	return true;
}

std::filesystem::path game_data_dir()
{
	return host_exe_dir().parent_path(); // luanti.exe lives in <game>/bin
}

unsigned long process_id()
{
	return GetCurrentProcessId();
}

void report_ready(bool ok)
{
	wchar_t name[64];
	wsprintfW(name, L"Local\\PrismaReady-%lu", GetCurrentProcessId());
	if (HANDLE ev = OpenEventW(EVENT_MODIFY_STATE, FALSE, name)) {
		if (ok)
			SetEvent(ev);
		CloseHandle(ev);
	}
}

void open_folder(const std::filesystem::path &folder)
{
	ShellExecuteW(nullptr, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

} // namespace prisma::platform

// prisma_core.dll is loaded into luanti.exe by the launcher while the game
// is still suspended, before it has created any window or GL context.
BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID)
{
	if (reason == DLL_PROCESS_ATTACH) {
		DisableThreadLibraryCalls(instance);
		prisma::start();
	}
	return TRUE;
}
