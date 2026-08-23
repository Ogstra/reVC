#pragma once

// PlatformTime_GetMs() es la unica fuente de reloj monotonico sub-milisegundo
// del engine. Ningun otro archivo de src/core o src/skel debe llamar
// directamente a std::chrono, QueryPerformanceCounter o clock_gettime: todo
// consumo de tiempo real pasa por aqui, para que el motor tenga exactamente
// una implementacion de reloj (sin divergencia de tipo ni de precision entre
// plataformas).
double PlatformTime_GetMs(void);
