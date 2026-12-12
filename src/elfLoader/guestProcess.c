#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <errno.h>
#include <stdlib.h>
#include <limits.h>
#include <wchar.h>
#include "guestProcess.h"
#include "../log/log.h"

static const wchar_t replayMarker[] = L"KITTENTOOLS_GUEST_PARENT_PID";
static bool replayEnabled;
static bool forkCalled;
static HANDLE childProcess;
static HANDLE childJob;
static DWORD childPid;
static int childSignal;

void guest_process_enable_replay(void)
{
    replayEnabled = true;
}

bool guest_process_replay_enabled(void)
{
    return replayEnabled;
}

bool guest_process_is_replay(void)
{
    return guest_process_parent_pid() != 1;
}

int guest_process_parent_pid(void)
{
    wchar_t value[16];
    DWORD length = GetEnvironmentVariableW(replayMarker, value, 16);
    if (!length || length >= 16)
        return 1;
    wchar_t *end;
    unsigned long pid = wcstoul(value, &end, 10);
    return *end == L'\0' && pid > 1 && pid <= INT_MAX ? (int)pid : 1;
}

/* WMMT4 forks at the very start of main, before it starts threads or opens its
 * devices. Re-entering the loader reaches the child branch with fresh handles. */
int guest_process_fork(void)
{
    if (forkCalled)
    {
        errno = ENOSYS;
        return -1;
    }
    forkCalled = true;
    if (guest_process_is_replay())
        return 0;

    wchar_t executable[MAX_PATH];
    DWORD length = GetModuleFileNameW(NULL, executable, MAX_PATH);
    if (!length || length >= MAX_PATH)
    {
        errno = ENAMETOOLONG;
        return -1;
    }

    wchar_t *command = _wcsdup(GetCommandLineW());
    if (!command)
    {
        errno = ENOMEM;
        return -1;
    }

    /* A crash or a forced close of the parent must also stop the child. */
    HANDLE job = CreateJobObjectW(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {0};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    STARTUPINFOW startup = {.cb = sizeof(startup)};
    PROCESS_INFORMATION process = {0};

    BOOL ready = job && SetInformationJobObject(job, JobObjectExtendedLimitInformation,
                                                &limits, sizeof(limits));
    wchar_t parentPid[16];
    swprintf(parentPid, 16, L"%lu", GetCurrentProcessId());
    BOOL marked = ready && SetEnvironmentVariableW(replayMarker, parentPid);
    BOOL created = marked && CreateProcessW(executable, command, NULL, NULL, FALSE,
                                            CREATE_NO_WINDOW | CREATE_SUSPENDED,
                                            NULL, NULL, &startup, &process);
    DWORD error = GetLastError();
    if (marked)
        SetEnvironmentVariableW(replayMarker, NULL);
    free(command);

    if (created)
    {
        ready = AssignProcessToJobObject(job, process.hProcess) &&
                ResumeThread(process.hThread) != (DWORD)-1;
        error = GetLastError();
        CloseHandle(process.hThread);
        if (ready)
        {
            childProcess = process.hProcess;
            childJob = job;
            childPid = process.dwProcessId;
            log_info(plfBridges, "Started guest child process %lu", childPid);
            return (int)childPid;
        }
        TerminateProcess(process.hProcess, 1);
        CloseHandle(process.hProcess);
    }
    if (job)
        CloseHandle(job);
    log_error(plfBridges, "Could not start guest child process (%lu)", error);
    errno = EAGAIN;
    return -1;
}

int guest_process_waitpid(int pid, int *status, int options)
{
    if (!childProcess || (pid != -1 && pid != (int)childPid))
    {
        errno = ECHILD;
        return -1;
    }
    DWORD wait = WaitForSingleObject(childProcess, (options & 1) ? 0 : INFINITE);
    if (wait == WAIT_TIMEOUT)
        return 0;

    DWORD code;
    if (wait != WAIT_OBJECT_0 || !GetExitCodeProcess(childProcess, &code))
    {
        errno = ECHILD;
        return -1;
    }
    if (status)
        *status = childSignal ? childSignal : (int)((code & 0xff) << 8);
    log_info(plfBridges, "Guest child process %lu exited with code %lu", childPid, code);
    CloseHandle(childProcess);
    CloseHandle(childJob);
    childProcess = NULL;
    childJob = NULL;
    return (int)childPid;
}

int guest_process_kill(int pid, int sig)
{
    if (!childProcess || pid != (int)childPid)
    {
        errno = ESRCH;
        return -1;
    }
    if (sig == 0)
        return 0;
    if (sig != 9 && sig != 15)
    {
        errno = EINVAL;
        return -1;
    }
    if (!TerminateProcess(childProcess, 128 + sig) &&
        WaitForSingleObject(childProcess, 0) != WAIT_OBJECT_0)
    {
        errno = EPERM;
        return -1;
    }
    childSignal = sig;
    return 0;
}
