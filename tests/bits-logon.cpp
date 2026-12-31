// Exercise Windows user registration through a suspended, private BITS job.
// Do not resume it or contact a server. Cancel even when AddFile fails.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <initguid.h>
#include <bits.h>
#include <cstdio>
#include <cwchar>

int main()
{
    wchar_t temp[MAX_PATH]{}, path[MAX_PATH]{};
    const DWORD n = GetTempPathW(MAX_PATH, temp);
    if (!n || n >= MAX_PATH) return 1;
    const int len = std::swprintf(path, MAX_PATH, L"%lsPW-BITS-%lu-%llu.tmp",
                                   temp, GetCurrentProcessId(), GetTickCount64());
    if (len < 0 || len >= MAX_PATH || GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES ||
        GetLastError() != ERROR_FILE_NOT_FOUND) return 2;
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 3;

    IBackgroundCopyManager* manager = nullptr;
    IBackgroundCopyJob* job = nullptr;
    GUID id{};
    const HRESULT activation = CoCreateInstance(CLSID_BackgroundCopyManager, nullptr, CLSCTX_LOCAL_SERVER,
                                                 IID_IBackgroundCopyManager, reinterpret_cast<void**>(&manager));
    HRESULT create = E_PENDING, add = E_PENDING, state = E_PENDING, checked = E_PENDING, cancel = E_PENDING;
    BG_JOB_STATE status = BG_JOB_STATE_ERROR;
    BG_JOB_PROGRESS progress{};
    if (SUCCEEDED(activation)) {
        create = manager->CreateJob(L"ParallelWin suspended job test", BG_JOB_TYPE_DOWNLOAD, &id, &job);
        if (SUCCEEDED(create)) {
            state = job->GetState(&status);
            if (SUCCEEDED(state) && status == BG_JOB_STATE_SUSPENDED) {
                add = job->AddFile(L"http://127.0.0.1/unused", path);
                checked = job->GetProgress(&progress);
            }
            cancel = job->Cancel();
            if (FAILED(cancel)) {
                wchar_t text[40]{};
                if (StringFromGUID2(id, text, 40)) std::printf("Uncancelled test job %ls\n", text);
            }
            job->Release();
        }
        manager->Release();
    }
    CoUninitialize();
    std::printf("activation=%08lx create=%08lx add=%08lx state=%08lx suspended=%d progress=%08lx cancel=%08lx\n",
                static_cast<DWORD>(activation), static_cast<DWORD>(create), static_cast<DWORD>(add),
                static_cast<DWORD>(state), status == BG_JOB_STATE_SUSPENDED,
                static_cast<DWORD>(checked), static_cast<DWORD>(cancel));
    if (FAILED(activation) || FAILED(create) || FAILED(add) || FAILED(state) || FAILED(checked) ||
        status != BG_JOB_STATE_SUSPENDED || progress.FilesTotal != 1 || progress.BytesTransferred ||
        cancel != S_OK || GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES)
        return 4;
    std::puts("BITS_SUSPENDED_JOB_OK");
    return 0;
}
