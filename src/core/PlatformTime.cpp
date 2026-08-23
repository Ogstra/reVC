#include "PlatformTime.h"

#include <chrono>

double PlatformTime_GetMs(void)
{
	// Ancla perezosa, thread-safe por "magic statics" de C++11. El path de
	// simulacion de este proyecto es single-threaded, asi que esto es
	// higiene, no una necesidad real de sincronizacion.
	static const auto start = std::chrono::steady_clock::now();

	return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}
