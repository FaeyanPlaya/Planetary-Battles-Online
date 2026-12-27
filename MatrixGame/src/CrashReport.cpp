// MatrixGame - licensed under GPLv2 or any later version.
#include "CrashReport.hpp"

#include "CException.hpp"
#include "utils.hpp"

#include <dbghelp.h>
#include <cstring>
#include <exception>
#include <time.h>

namespace CrashReport {
namespace {

void write_time(FILE *out) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    std::fprintf(out, "== %04u-%02u-%02u %02u:%02u:%02u pid %lu thread %lu: ", t.wYear, t.wMonth, t.wDay, t.wHour,
                 t.wMinute, t.wSecond, GetCurrentProcessId(), GetCurrentThreadId());
}

// module+offset, or the bare address outside every module.
void write_where(FILE *out, uintptr_t address) {
    HMODULE module = nullptr;
    char name[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(address), &module) &&
        module) {
        GetModuleFileNameA(module, name, MAX_PATH);
        const char *base = std::strrchr(name, '\\');
        std::fprintf(out, "%016llx %s+0x%llx\n", address, base ? base + 1 : name,
                     address - reinterpret_cast<uintptr_t>(module));
    }
    else {
        std::fprintf(out, "%016llx\n", address);
    }
}

bool executable(uintptr_t address) {
    MEMORY_BASIC_INFORMATION m;
    return address >= 0x10000 &&
           VirtualQuery(reinterpret_cast<const void *>(address), &m, sizeof m) &&
           m.State == MEM_COMMIT &&
           (m.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY));
}

}  // namespace

void write_fault(FILE *out, const EXCEPTION_POINTERS &ep) {
    const EXCEPTION_RECORD &r = *ep.ExceptionRecord;
    write_time(out);
    std::fprintf(out, "fault 0x%08lx at ", r.ExceptionCode);
    write_where(out, reinterpret_cast<uintptr_t>(r.ExceptionAddress));
    if (r.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r.NumberParameters >= 2) {
        const ULONG_PTR kind = r.ExceptionInformation[0];
        std::fprintf(out, "%s 0x%016llx\n", kind == 0 ? "reading" : kind == 1 ? "writing" : "executing",
                     r.ExceptionInformation[1]);
    }
    const CONTEXT &c = *ep.ContextRecord;
    std::fprintf(out, "rax=%016llx rbx=%016llx rcx=%016llx rdx=%016llx rsi=%016llx rdi=%016llx "
                      "rbp=%016llx rsp=%016llx rip=%016llx\n",
                 c.Rax, c.Rbx, c.Rcx, c.Rdx, c.Rsi, c.Rdi, c.Rbp, c.Rsp, c.Rip);
    // Return-address candidates in the committed stack region.
    const auto *sp = reinterpret_cast<const uintptr_t *>(c.Rsp);
    MEMORY_BASIC_INFORMATION m;
    if (sp && VirtualQuery(sp, &m, sizeof m) && m.State == MEM_COMMIT &&
        !(m.Protect & (PAGE_GUARD | PAGE_NOACCESS))) {
        const uintptr_t *end = reinterpret_cast<const uintptr_t *>(static_cast<const char *>(m.BaseAddress) + m.RegionSize);
        int written = 0;
        for (const uintptr_t *p = sp; p < end && written < 64; ++p) {
            if (!executable(*p))
                continue;
            std::fprintf(out, "  [rsp+%x] ", static_cast<unsigned>((p - sp) * sizeof(uintptr_t)));
            write_where(out, *p);
            ++written;
        }
    }
    std::fflush(out);
}

void write_exception(FILE *out, const char *what) {
    write_time(out);
    std::fprintf(out, "exception: %s\n", what ? what : "?");
    std::fflush(out);
}

namespace {
// The fault's memory too (logs\crash.dmp, the last only: a few MB): crash.txt's addresses tell where, the dump what
// the objects there held. dbghelp is Windows' own, loaded only now.
bool write_dump(const EXCEPTION_POINTERS &ep) {
    using Write = decltype(&MiniDumpWriteDump);
    HMODULE dbghelp = LoadLibraryW(L"dbghelp.dll");
    const auto write =
            dbghelp ? reinterpret_cast<Write>(reinterpret_cast<void *>(GetProcAddress(dbghelp, "MiniDumpWriteDump")))
                    : nullptr;
    if (!write)
        return false;
    HANDLE file = CreateFileW(L"logs\\crash.dmp", GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    MINIDUMP_EXCEPTION_INFORMATION info{GetCurrentThreadId(), const_cast<EXCEPTION_POINTERS *>(&ep), FALSE};
    const auto flags = static_cast<MINIDUMP_TYPE>(
        MiniDumpWithDataSegs | MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo);
    const BOOL done = write(GetCurrentProcess(), GetCurrentProcessId(), file, flags, &info, nullptr, nullptr);
    CloseHandle(file);
    return done != FALSE;
}
}  // namespace

bool fault(const EXCEPTION_POINTERS &ep) {
    FILE *out = std::fopen(file_name, "a");
    if (!out)
        return false;
    write_fault(out, ep);
    std::fclose(out);
    const bool dumped = write_dump(ep);
    if ((out = std::fopen(file_name, "a"))) {
        std::fprintf(out, "  dump: %s\n", dumped ? "logs\\crash.dmp" : "not written");
        std::fclose(out);
    }
    return true;
}

bool exception(const char *what) {
    FILE *out = std::fopen(file_name, "a");
    if (!out)
        return false;
    write_exception(out, what);
    std::fclose(out);
    return true;
}

std::string current_exception() {
    try {
        throw;
    }
    catch (const Base::CException &e) {
        return utils::from_wstring(e.Info());
    }
    catch (const std::exception &e) {
        return e.what();
    }
    catch (...) {
        return "unknown C++ exception";
    }
}

}  // namespace CrashReport
