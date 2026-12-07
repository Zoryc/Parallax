// JNI entry points of com.lvonasek.arcore3dscanner.ml.AiDepth (optional AI depth, step 5).
// Kept out of app.cc: the reconstruction is reached through oc::g_reconstruction (reconstr.cc).
#include <atomic>
#include <map>  // thread/reconstr.h -> editor/selector.h needs it
#include <mutex>
#include <string>
#include <jni.h>
#include <android/log.h>

#include <ml/ai_rebuild.h>
#include <thread/reconstr.h>

namespace oc {
    extern Reconstruction* g_reconstruction;
}

namespace {
    std::atomic<bool> g_cancel(false);
    std::mutex g_stats_mutex;
    std::string g_last_result;

    std::string ToString(JNIEnv* env, jstring s) {
        if (!s) return "";
        const char* c = env->GetStringUTFChars(s, nullptr);
        std::string out = c ? c : "";
        if (c) env->ReleaseStringUTFChars(s, c);
        return out;
    }
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_lvonasek_arcore3dscanner_ml_AiDepth_nativeRebuild(JNIEnv* env, jclass, jstring path, jstring name,
                                                            jstring version, jint kind, jint width, jint height,
                                                            jint prompt_width, jint prompt_height, jboolean fp16) {
    if (!oc::g_reconstruction || !oc::g_reconstruction->dataset)
        return JNI_FALSE;
    oc::ml::AiRebuildOptions options;
    options.model.path = ToString(env, path);
    options.model.name = ToString(env, name);
    options.model.version = ToString(env, version);
    options.model.kind = kind == 1 ? oc::ml::DepthKind::DEPTH :
                         kind == 2 ? oc::ml::DepthKind::METRIC_PROMPT : oc::ml::DepthKind::DISPARITY;
    options.model.width = width;
    options.model.height = height;
    options.model.prompt_width = prompt_width;
    options.model.prompt_height = prompt_height;
    options.model.precision = fp16 ? oc::ml::Precision::FP16 : oc::ml::Precision::FP32;
    // g_cancel is not reset here: a cancel sent between AiDepth.enhance marking the rebuild
    // as running and this call must still stop it. AiDepth resets it after the rebuild.
    oc::ml::AiRebuildStats stats;
    std::string error;
    bool ok = oc::ml::AiRebuild(oc::g_reconstruction, options, &g_cancel, &stats, &error);
    char buffer[512];
    if (ok) {
        snprintf(buffer, sizeof(buffer), "%d frames, %d fitted, %lld AI points (%lld ARCore), %.0f ms per frame, %.1f s",
                 stats.frames, stats.fitted, stats.ai_points, stats.arcore_points,
                 stats.frames - stats.failed > 0 ? stats.inference_ms / (stats.frames - stats.failed) : 0.0,
                 stats.total_s);
    } else {
        snprintf(buffer, sizeof(buffer), "failed: %s", error.c_str());
    }
    {
        std::lock_guard<std::mutex> lock(g_stats_mutex);
        g_last_result = buffer;
    }
    __android_log_print(ANDROID_LOG_INFO, "3DScanAI", "AiDepth.rebuild: %s", buffer);
    return ok ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT void JNICALL
Java_com_lvonasek_arcore3dscanner_ml_AiDepth_nativeCancel(JNIEnv*, jclass) {
    g_cancel = true;
}

extern "C" JNIEXPORT void JNICALL
Java_com_lvonasek_arcore3dscanner_ml_AiDepth_nativeResetCancel(JNIEnv*, jclass) {
    g_cancel = false;
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_lvonasek_arcore3dscanner_ml_AiDepth_nativeLastResult(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_stats_mutex);
    return env->NewStringUTF(g_last_result.c_str());
}
