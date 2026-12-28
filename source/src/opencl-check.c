// SPDX-License-Identifier: MIT
// Require an actual Mali GPU and verify every element written by its OpenCL kernel.
#define CL_TARGET_OPENCL_VERSION 120
#include <CL/cl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define N 65536
static void check(cl_int status, const char *name) {
    if (status != CL_SUCCESS) {
        fprintf(stderr, "%s returned %d\n", name, status);
        exit(1);
    }
}
#define CHECK(x) check((x), #x)

int main(void) {
    cl_uint count = 0;
    cl_platform_id platforms[16];
    cl_device_id dev = NULL;
    cl_int err;
    CHECK(clGetPlatformIDs(16, platforms, &count));
    for (cl_uint p = 0; !dev && p < count && p < 16; ++p) {
        cl_device_id devices[16];
        cl_uint nd = 0;
        err = clGetDeviceIDs(platforms[p], CL_DEVICE_TYPE_GPU, 16, devices, &nd);
        if (err == CL_DEVICE_NOT_FOUND) continue;
        check(err, "clGetDeviceIDs");
        for (cl_uint d = 0; d < nd && d < 16; ++d) {
            char name[256] = {0}, version[512] = {0};
            CHECK(clGetDeviceInfo(devices[d], CL_DEVICE_NAME, sizeof(name), name, NULL));
            CHECK(clGetDeviceInfo(devices[d], CL_DEVICE_VERSION, sizeof(version), version, NULL));
            printf("GPU %s (%s)\n", name, version);
            if (strstr(name, "Mali") || strstr(name, "Panfrost")) {
                dev = devices[d];
                break;
            }
        }
    }
    if (!dev) {
        fprintf(stderr, "No Mali OpenCL GPU selected.\n");
        return 2;
    }
    cl_context ctx = clCreateContext(NULL, 1, &dev, NULL, NULL, &err);
    check(err, "clCreateContext");
    cl_command_queue queue = clCreateCommandQueue(ctx, dev, 0, &err);
    check(err, "clCreateCommandQueue");
    const char *source =
        "__kernel void transform(__global uint *v) { "
        "uint i = get_global_id(0); v[i] = 7u*v[i] + i*i; }";
    cl_program program = clCreateProgramWithSource(ctx, 1, &source, NULL, &err);
    check(err, "clCreateProgramWithSource");
    err = clBuildProgram(program, 1, &dev, NULL, NULL, NULL);
    if (err != CL_SUCCESS) {
        char msg[8192] = {0};
        clGetProgramBuildInfo(program, dev, CL_PROGRAM_BUILD_LOG, sizeof(msg)-1, msg, NULL);
        fprintf(stderr, "%s\n", msg);
        check(err, "clBuildProgram");
    }
    cl_kernel kernel = clCreateKernel(program, "transform", &err);
    check(err, "clCreateKernel");
    cl_uint data[N];
    for (cl_uint i = 0; i < N; i++) data[i] = i + 13u;
    cl_mem buf = clCreateBuffer(ctx, CL_MEM_READ_WRITE | CL_MEM_COPY_HOST_PTR,
                                sizeof(data), data, &err);
    check(err, "clCreateBuffer");
    CHECK(clSetKernelArg(kernel, 0, sizeof(buf), &buf));
    const size_t global = N;
    CHECK(clEnqueueNDRangeKernel(queue, kernel, 1, NULL, &global, NULL, 0, NULL, NULL));
    CHECK(clEnqueueReadBuffer(queue, buf, CL_TRUE, 0, sizeof(data), data, 0, NULL, NULL));
    for (cl_uint i = 0; i < N; ++i) {
        if (data[i] != 7u*(i+13u)+i*i) {
            fprintf(stderr, "Incorrect GPU result at index %u\n", i);
            return 1;
        }
    }
    CHECK(clReleaseMemObject(buf));
    CHECK(clReleaseKernel(kernel));
    CHECK(clReleaseProgram(program));
    CHECK(clReleaseCommandQueue(queue));
    CHECK(clReleaseContext(ctx));
    printf("Verified all %d GPU results\n", N);
    return 0;
}
