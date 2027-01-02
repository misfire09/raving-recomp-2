// Read before every C++ file: what the source takes for granted from Microsoft's compiler.
#pragma once
#include <algorithm>
#include <csetjmp>
extern "C" {
int _set_FMA3_enable(int);
// Microsoft's takes only the buffer.
int raving_setjmp(jmp_buf, void*) __asm__("_setjmp") __attribute__((__nothrow__, __returns_twice__));
}
#undef setjmp
#define setjmp(buffer) raving_setjmp((buffer), __builtin_frame_address(0))
#define _setjmp(buffer) setjmp(buffer)
