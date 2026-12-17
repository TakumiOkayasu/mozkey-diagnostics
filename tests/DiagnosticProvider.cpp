// CI only. The workflow checks the exported file's hash before this process
// loads it. Do not register the DLL as an IME or change the desktop profile.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "../resident/Provider.hpp"
#include <iostream>

int wmain(int argc, wchar_t **argv) {
	const auto pid = GetCurrentProcessId();
	if (argc != 2 || resident::Registration(pid) == "registered") {
		return 1;
	}
	const auto module =
		LoadLibraryExW(argv[1], nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
	if (!module) {
		std::cerr << "Cannot load the exported TIP, Win32 error "
				  << GetLastError() << '\n';
		return 2;
	}
	const auto loaded = resident::Registration(pid);
	const auto another = resident::Registration(MAXDWORD);
	std::cout << "Target PID " << loaded << ", unrelated PID " << another
			  << '\n';
	if (loaded != "registered" || another != "notObserved") {
		return 3;
	}
	return 0;
}
