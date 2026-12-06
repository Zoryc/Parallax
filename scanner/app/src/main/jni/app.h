#ifndef APP_H
#define APP_H

#include <jni.h>
#include <string>

#include <editor/effector.h>
#include <editor/selector.h>
#include <gl/blockbuffers.h>
#include <thread/reconstr.h>

namespace oc {

    struct EditorBackup {
        std::vector<Mesh> mesh;
    };

    class App {
    public:
        App();
        bool OnARServiceConnected(JNIEnv *env, jobject context, double res, double dmin,
                                  double dmax, int noise, bool holesFilling, bool poseCorrection,
                                  bool distortion, bool offset, bool flashlight, int mode,
                                  bool clearing, std::string dataset);
        void OnSurfaceChanged(int width, int height, bool fullhd);
        bool OnDrawFrame(bool facemode, float compassYaw, int viewmode, bool anchors, bool grid, bool smooth);
        bool OnDrawScan(glm::vec3 pos, bool zoomable);
        void OnToggleButtonClicked(bool t3dr_is_running);
        void OnClearButtonClicked();
        void OnUndoButtonClicked(bool fromUser, bool texturize);
        void OnUndoPreviewUpdate(int frames);
        void OnPause();

        void Extract(std::string path, int mode);
        bool Load(std::string filename);
        void Optimize(std::string filename);
        bool Save(std::string filename);
        void SaveWithTextures(std::string filename);
        void SetTextureParams(int detail, int res, int count);
        /** Textures `input` into `output`. False (error reported via Errors) when there is
         *  no textured output; the input model is left as it was. */
        bool Texturize(std::string input, std::string output, bool poisson, bool twoPass);
        /** Debug builds: failures to force for tests (debug.scanner.fail, see Main). */
        void SetDebugFailures(const std::string& value);
        bool DebugFailure(const char* what);
        /** New EGL context: GPU objects of the old one are gone. */
        void OnSurfaceCreated();

        bool AnimFinished();
        bool DidARJump();
        float GetView(int axis);
        float GetDistance(float x1, float y1, float x2, float y2);
        float GetFloorLevel(float x, float y, float z);
        void SetView(float p, float y, float mx, float my, float mz, float o, bool g);
        std::string GetEvent();
        void SetEvent(std::string value);
        void SetPhotoMode(bool on);
        int GetScanSize();

        void Backup();
        void Restore();
        void ApplyEffect(Effector::Effect effect, float value, int axis);
        void PreviewEffect(Effector::Effect effect, float value, int axis);
        void ShowNormals(bool on);

        void ApplySelection(float x, float y, bool triangle);
        void CompleteSelection(bool inverse);
        void MultSelection(bool increase);
        void CircleSelection(float x, float y, float radius, bool invert);
        void RectSelection(float x1, float y1, float x2, float y2, bool invert);

    private:
        void CapturePendingFrame();
        void DropPendingFrame();
        void LogDrawStats(const struct timespec& t0);

        // A frame with fresh depth taken while the worker was busy (GL thread only):
        // fused as soon as the worker is free, so depth that arrives during a job is not
        // lost. One deep; a newer one replaces it.
        struct PendingFrame {
            Image* image = nullptr;
            std::vector<glm::vec4> points;
            glm::mat4 calibration;
            std::vector<float> distortion;
            std::vector<glm::mat4> pose;
            double timestamp = 0;
            glm::mat4 viewmat;
        };
        PendingFrame pending_;
        std::atomic<bool> dropPending_{false};   // set by Clear/Save, done by the GL thread
        int pendingCaptured_ = 0, pendingUsed_ = 0, pendingReplaced_ = 0;
        // ArSession calls outside render_mutex_ (Process) against Clear/OnPause/resize.
        // Lock order: render_mutex_ before ar_mutex_; never wait for render_mutex_ while
        // holding ar_mutex_.
        std::mutex ar_mutex_;
        std::mutex debugMutex_;
        std::string debugFailures_;
        double drawStatsStart = 0, drawStatsSum = 0, drawStatsMax = 0;
        int drawStatsFrames = 0;

        //objects
        ARCoreService* ar;
        Reconstruction reconstruction;
        Effector editor;
        Selector selector;
        BlockBuffers blocks;   // GPU buffers of the scan's blocks (GL thread)
        std::vector<EditorBackup> backups;
        //status
        bool gyro, oriented;
        //transform
        float movex, lastMovex;
        float movey, lastMovey;
        float movez, lastMovez;
        float orbit, lastOrbit;
        float pitch, lastPitch;
        float yaw, lastYaw;
        float lowest;
    };
}

#endif
