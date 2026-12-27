int pocketnt_gpu_main(int argc, char** argv);

extern "C" __attribute__((visibility("default"))) int HondowsRendererProbe()
{
    char name[] = "pntgpu";
    char probe[] = "--probe";
    char* argv[] = {name, probe, nullptr};
    return pocketnt_gpu_main(2, argv);
}
