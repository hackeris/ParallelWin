int pocketnt_gpu_main(int argc, char** argv);
int pocketnt_gpu_info(int fd);

extern "C" __attribute__((visibility("default"))) int HondowsRendererInfo(int fd)
{
    return pocketnt_gpu_info(fd);
}

extern "C" __attribute__((visibility("default"))) int HondowsRendererRun()
{
    char program[] = "pntgpu";
    char* argv[] = {program, nullptr};
    return pocketnt_gpu_main(1, argv);
}

extern "C" __attribute__((visibility("default"))) int HondowsRendererProbe()
{
    char name[] = "pntgpu";
    char probe[] = "--probe";
    char* argv[] = {name, probe, nullptr};
    return pocketnt_gpu_main(2, argv);
}
