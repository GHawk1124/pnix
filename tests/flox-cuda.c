#define _GNU_SOURCE
#include <dlfcn.h>
#include <string.h>
#include <cuda.h>
#include <cuda_runtime_api.h>
#include <nvrtc.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(call) do { int rc = (call); if (rc) { \
    fprintf(stderr, "%s failed (%d)\n", #call, rc); return 1; } } while (0)

int main(void) {
    Dl_info driver;
    const char *base = getenv("PNIX_HOME");
    if (!base || !dladdr((void *)cuModuleLoadData, &driver) ||
        strncmp(driver.dli_fname, base, strlen(base)) ||
        strncmp(driver.dli_fname + strlen(base), "/nvidia/", 8)) {
        fputs("libcuda did not load through pnix passthrough\n", stderr);
        return 1;
    }
    printf("Loaded driver: %s\n", driver.dli_fname);
    struct cudaDeviceProp gpu;
    CHECK(cudaSetDevice(0));
    CHECK(cudaGetDeviceProperties(&gpu, 0));
    int runtime, major, minor;
    CHECK(cudaRuntimeGetVersion(&runtime));
    CHECK(nvrtcVersion(&major, &minor));
    printf("%s, sm_%d%d, runtime %d, NVRTC %d.%d\n",
           gpu.name, gpu.major, gpu.minor, runtime, major, minor);
    const char *source =
        "extern \"C\" __global__ void transform(int *x) {"
        " int i = blockIdx.x * blockDim.x + threadIdx.x;"
        " x[i] = 3 * x[i] + 7; }";
    char arch[64];
    snprintf(arch, sizeof arch, "--gpu-architecture=sm_%d%d", gpu.major, gpu.minor);
    const char *options[] = {arch};
    nvrtcProgram prog;
    CHECK(nvrtcCreateProgram(&prog, source, "transform.cu", 0, NULL, NULL));
    if (nvrtcCompileProgram(prog, 1, options) != NVRTC_SUCCESS) {
        size_t length;
        CHECK(nvrtcGetProgramLogSize(prog, &length));
        char *log = malloc(length);
        CHECK(nvrtcGetProgramLog(prog, log));
        fputs(log, stderr);
        return 1;
    }
    size_t size;
    CHECK(nvrtcGetCUBINSize(prog, &size));
    void *image = malloc(size);
    CHECK(nvrtcGetCUBIN(prog, image));
    size_t ptx_size;
    CHECK(nvrtcGetPTXSize(prog, &ptx_size));
    char *ptx = malloc(ptx_size);
    CHECK(nvrtcGetPTX(prog, ptx));
    CHECK(nvrtcDestroyProgram(&prog));
    CUmodule module;
    CUfunction kernel;
    CHECK(cuModuleLoadData(&module, ptx));
    CHECK(cuModuleUnload(module));
    free(ptx);
    puts("PASS: driver JIT loaded NVRTC PTX");
    CHECK(cuModuleLoadData(&module, image));
    CHECK(cuModuleGetFunction(&kernel, module, "transform"));
    enum { N = 65536 };
    int values[N];
    for (int i = 0; i < N; ++i) values[i] = i;
    void *device;
    CHECK(cudaMalloc(&device, sizeof values));
    CHECK(cudaMemcpy(device, values, sizeof values, cudaMemcpyHostToDevice));
    void *args[] = {&device};
    CHECK(cuLaunchKernel(kernel, N/256, 1, 1, 256, 1, 1, 0, NULL, args, NULL));
    CHECK(cudaDeviceSynchronize());
    CHECK(cudaMemcpy(values, device, sizeof values, cudaMemcpyDeviceToHost));
    CHECK(cudaFree(device));
    CHECK(cuModuleUnload(module));
    free(image);
    for (int i = 0; i < N; ++i)
        if (values[i] != 3*i + 7) { fprintf(stderr, "Mismatch at %d\n", i); return 1; }
    printf("PASS: %d/%d GPU results match CPU reference\n", N, N);
}
