// The shell must find these directories without KF_FLAG_CREATE. GetFileAttributesW
// checks that the path is a directory, not just a registered shell name.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shlobj.h>
#include <initguid.h>
#include <knownfolders.h>

#include <cstdio>

namespace {
struct FolderCase {
    const char* name;
    const KNOWNFOLDERID& id;
};
#define FOLDER(x) {#x, FOLDERID_##x}
const FolderCase folders[] = {
    FOLDER(PublicDesktop), FOLDER(PublicDocuments), FOLDER(PublicDownloads), FOLDER(PublicMusic),
    FOLDER(PublicPictures), FOLDER(PublicVideos), FOLDER(ProgramFilesCommon), FOLDER(Startup),
    FOLDER(CommonStartup), FOLDER(Templates), FOLDER(CommonTemplates), FOLDER(Recent), FOLDER(Documents)
};
#undef FOLDER
}

int main()
{
    unsigned failed{};
    for (const FolderCase& folder : folders) {
        PWSTR path{};
        const HRESULT status = SHGetKnownFolderPath(folder.id, KF_FLAG_DEFAULT, nullptr, &path);
        const DWORD attributes = SUCCEEDED(status) && path ? GetFileAttributesW(path) : INVALID_FILE_ATTRIBUTES;
        if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY)) {
            std::printf("%s hr=%08lx attributes=%08lx\n", folder.name, static_cast<unsigned long>(status), attributes);
            ++failed;
        }
        CoTaskMemFree(path);
    }
    if (failed) return 1;
    std::puts("KNOWN_FOLDERS_OK");
    return 0;
}
