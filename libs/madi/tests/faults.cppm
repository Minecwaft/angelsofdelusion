module;
#include <windows.h>
export module madi_tests.faults;

export void native_fault_for_test() {
    SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
    RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, nullptr);
}
