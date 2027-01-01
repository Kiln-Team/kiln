// SPDX-License-Identifier: MIT
// Host stand-in for the Win32 names screen.cpp uses: a clock the test sets (test_service.cpp).
#pragma once
union LARGE_INTEGER {
    long long QuadPart;
};
inline long long g_test_microseconds = 0;
inline int QueryPerformanceFrequency(LARGE_INTEGER* f) { return f->QuadPart = 1'000'000, 1; }
inline int QueryPerformanceCounter(LARGE_INTEGER* c) { return c->QuadPart = g_test_microseconds, 1; }
