// Phone benchmark for the AI-depth models (Phase A of step 5). Uses the same LiteRT wrapper as the
// app (common/ml/litert_runtime.cc). Built with ndk-build as a stand-alone executable:
//
//   adb push libs/arm64-v8a/aibench libLiteRt.so libLiteRtClGlAccelerator.so libc++_shared.so /data/local/tmp/ai/
//   adb shell "cd /data/local/tmp/ai && LD_LIBRARY_PATH=. ./aibench --model m.tflite --accel gpu --precision fp16 \
//              --warmup 3 --runs 20 [--input frame.f32 [--input prompt.f32]] [--out out.f32] [--seconds 120]"
//
// Inputs are raw little-endian float32 files in the model's input layout (tools/ml/eval.py writes
// them); without --input the image is random. Prints one "RESULT {json}" line.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <time.h>
#include <unistd.h>

#include <ml/litert_runtime.h>

namespace {
    double NowS() {
        struct timespec t;
        clock_gettime(CLOCK_MONOTONIC, &t);
        return t.tv_sec + t.tv_nsec * 1e-9;
    }

    long ReadStatusKb(const char* key) {
        FILE* f = fopen("/proc/self/status", "r");
        if (!f) return -1;
        char line[256];
        long v = -1;
        size_t n = strlen(key);
        while (fgets(line, sizeof(line), f)) {
            if (strncmp(line, key, n) == 0) { v = atol(line + n); break; }
        }
        fclose(f);
        return v;
    }

    long ReadGpuMemKb() {
        char path[128];
        snprintf(path, sizeof(path), "/sys/class/kgsl/kgsl/proc/%d/gpumem", getpid());
        FILE* f = fopen(path, "r");
        if (!f) return -1;
        long bytes = -1;
        if (fscanf(f, "%ld", &bytes) != 1) bytes = -1;
        fclose(f);
        return bytes >= 0 ? bytes / 1024 : -1;
    }

    bool ReadFile(const std::string& path, float* dst, size_t count) {
        FILE* f = fopen(path.c_str(), "rb");
        if (!f) return false;
        size_t got = fread(dst, sizeof(float), count, f);
        fclose(f);
        return got == count;
    }

    double Percentile(std::vector<double> v, double p) {
        if (v.empty()) return 0;
        std::sort(v.begin(), v.end());
        size_t i = (size_t)std::min<double>(v.size() - 1, p * (v.size() - 1) + 0.5);
        return v[i];
    }
}

int main(int argc, char** argv) {
    std::string model_path, out_path, accel = "gpu", precision = "default";
    std::vector<std::string> inputs;
    int warmup = 3, runs = 20, threads = 0;
    double seconds = 0;
    for (int i = 1; i + 1 < argc; i += 2) {
        std::string k = argv[i], v = argv[i + 1];
        if (k == "--model") model_path = v;
        else if (k == "--accel") accel = v;
        else if (k == "--precision") precision = v;
        else if (k == "--threads") threads = atoi(v.c_str());
        else if (k == "--warmup") warmup = atoi(v.c_str());
        else if (k == "--runs") runs = atoi(v.c_str());
        else if (k == "--seconds") seconds = atof(v.c_str());
        else if (k == "--input") inputs.push_back(v);
        else if (k == "--out") out_path = v;
    }
    if (model_path.empty()) {
        fprintf(stderr, "usage: aibench --model m.tflite [--accel gpu|cpu] [--precision default|fp16|fp32] ...\n");
        return 2;
    }
    oc::ml::Precision prec = precision == "fp16" ? oc::ml::Precision::FP16 :
                             precision == "fp32" ? oc::ml::Precision::FP32 : oc::ml::Precision::DEFAULT;
    long rss0 = ReadStatusKb("VmRSS:");
    double t0 = NowS();
    std::string error;
    auto model = oc::ml::Model::Load(model_path, accel == "cpu" ? oc::ml::Accelerator::CPU : oc::ml::Accelerator::GPU,
                                     prec, threads, &error);
    double load_s = NowS() - t0;
    if (!model) {
        printf("RESULT {\"error\": \"%s\"}\n", error.c_str());
        return 1;
    }
    for (int i = 0; i < model->NumInputs(); i++) {
        size_t n = model->InputShape(i).Elements();
        float* d = model->Input(i);
        if (i < (int)inputs.size()) {
            if (!ReadFile(inputs[i], d, n)) {
                printf("RESULT {\"error\": \"cannot read %zu floats from %s\"}\n", n, inputs[i].c_str());
                return 1;
            }
        } else {
            srand(1);
            for (size_t j = 0; j < n; j++) d[j] = (i == 0) ? (rand() / (float)RAND_MAX - 0.5f) * 4.0f : rand() / (float)RAND_MAX;
        }
    }
    std::vector<double> times;
    double first_ms = 0;
    for (int i = 0; i < warmup; i++) {
        double ms = 0;
        if (!model->Run(&error, &ms)) { printf("RESULT {\"error\": \"%s\"}\n", error.c_str()); return 1; }
        if (i == 0) first_ms = ms;
    }
    double start = NowS();
    for (int i = 0; i < runs || (seconds > 0 && NowS() - start < seconds); i++) {
        double ms = 0;
        if (!model->Run(&error, &ms)) { printf("RESULT {\"error\": \"%s\"}\n", error.c_str()); return 1; }
        times.push_back(ms);
    }
    if (!out_path.empty()) {
        FILE* f = fopen(out_path.c_str(), "wb");
        if (f) {
            fwrite(model->Output(0), sizeof(float), model->OutputShape(0).Elements(), f);
            fclose(f);
        }
    }
    // the last 20 runs show the steady (possibly throttled) state of a long run
    std::vector<double> tail(times.end() - std::min<size_t>(times.size(), 20), times.end());
    std::string in_shape, out_shape;
    for (int d : model->InputShape(0).dims) in_shape += (in_shape.empty() ? "" : "x") + std::to_string(d);
    for (int d : model->OutputShape(0).dims) out_shape += (out_shape.empty() ? "" : "x") + std::to_string(d);
    printf("RESULT {\"model\": \"%s\", \"accel\": \"%s\", \"precision\": \"%s\", \"input\": \"%s\", \"output\": \"%s\", "
           "\"load_s\": %.2f, \"first_ms\": %.1f, \"runs\": %zu, \"median_ms\": %.1f, \"p90_ms\": %.1f, \"min_ms\": %.1f, "
           "\"tail_median_ms\": %.1f, \"rss_before_kb\": %ld, \"rss_peak_kb\": %ld, \"gpumem_kb\": %ld, \"elapsed_s\": %.1f}\n",
           model_path.c_str(), accel.c_str(), precision.c_str(), in_shape.c_str(), out_shape.c_str(), load_s, first_ms,
           times.size(), Percentile(times, 0.5), Percentile(times, 0.9), Percentile(times, 0.0), Percentile(tail, 0.5),
           rss0, ReadStatusKb("VmHWM:"), ReadGpuMemKb(), NowS() - start);
    return 0;
}
