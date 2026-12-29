int pocketnt_gpu_main(int argc, char** argv);
int pocketnt_gpu_run(int argc, char** argv, int socket_fd, int ring_fd);
int pocketnt_gpu_info(int fd);

extern "C" __attribute__((visibility("default"))) int HondowsRendererInfo(int fd)
{
    return pocketnt_gpu_info(fd);
}

extern "C" __attribute__((visibility("default"))) int HondowsRendererRun(int socket_fd, int ring_fd)
{
    char program[] = "pntgpu";
    char* argv[] = {program, nullptr};
    return pocketnt_gpu_run(1, argv, socket_fd, ring_fd);
}

extern "C" __attribute__((visibility("default"))) int HondowsRendererProbe()
{
    char name[] = "pntgpu";
    char probe[] = "--probe";
    char* argv[] = {name, probe, nullptr};
    return pocketnt_gpu_main(2, argv);
}
