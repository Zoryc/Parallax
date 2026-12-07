#ifndef THREAD_RECONSTRUCTION_H
#define THREAD_RECONSTRUCTION_H

#include <atomic>
#include <mutex>

#include <data/dataset.h>
#include <editor/selector.h>
#include <tango/retango.h>
#include <tango/scan.h>
#include <tango/texturize.h>
#include <thread/errors.h>
#include <thread/scene.h>
#include <thread/worker.h>

#include <opencv2/core.hpp>
#include <opencv2/features2d.hpp>
#include <opencv2/imgcodecs.hpp>

namespace oc {

    class Reconstruction {
    public:
        enum ReconstructionThread { DUMMY, POSE_CORRECTION, RECONSTRUCTION };

        struct CVDescription {
            std::vector< cv::KeyPoint > keypoints;
            cv::Mat descriptors;
        };

        Reconstruction();
        void AddPoses();
        CVDescription DetectFeatures(Image* frame);
        double GetAccuracy(std::vector<cv::DMatch>& matches, Reconstruction::CVDescription& a, Reconstruction::CVDescription& b);
        Tango3DR_CameraCalibration GetCalibration(int scale);
        std::string GetEvent();
        bool InitTexturing(std::string input, bool fast);
        void PreviewChange(int frames);
        void RenderGL(glm::mat4 matrix);
        /** GL thread: creates the pose-correction renderer (w x h render target). False if
         *  its FBO cannot be made; pose correction is then turned off. */
        bool EnsurePoseRenderer(int w, int h);
        void Setup(double res, double dmin, double dmax, int noise, bool holesFilling,
                   bool poseCorrection, bool distortion, bool clearing, std::string dataset_path);
        void SetPhotoMode(bool on);
        /** Runs one frame job on the worker. Call with binder_ taken; the job gives
         *  it back when it ends (or Start does, if the frame has to be dropped). */
        void Start(ReconstructionThread thread);
        /** Body of a frame job, on the worker thread. Gives binder_ back. */
        void RunJob(ReconstructionThread thread);
        void Undo(bool fromUser, bool applyTextures);

    public:
        //objects
        Dataset* dataset;
        Retango depth;
        Scene scene;
        TangoScan scan;
        TangoTexturize texturize;
        //synchronisation
        // binder_: the right to use the frame_* fields, the Tango3DR context and the
        // dataset. Taken by the GL thread for a frame and given back by the worker
        // (see FrameToken); everybody else takes and gives it back on one thread.
        // Lock order: binder_, then render_mutex_, then event_mutex_ (then
        // texturize.event_mutex, a leaf lock inside TangoTexturize::GetEvent/SetEvent).
        FrameToken binder_;
        std::mutex render_mutex_;
        std::mutex event_mutex_;
        // One persistent reconstruction thread; binder_ keeps it to one frame job at a time.
        // Never deleted (see Worker).
        Worker* worker_;
        //frame data
        glm::mat4 frame_calibration;
        std::vector<float> frame_distortion;
        glm::mat4 frame_viewmat;
        Image* frame_image = 0;
        std::vector<glm::vec4> frame_points;
        std::vector<glm::mat4> frame_pose;
        double frame_timestamp;
        bool frame_sparse;
        bool holes_filling;
        bool photo_mode;
        bool pose_correction;
        bool t3dr_is_running_;
        //tracking
        std::string event_;
        std::atomic<bool> jumped;
        std::atomic<bool> paused;
        std::atomic<bool> tracked;
        std::atomic<bool> lost;
        char pose_feedback[1024];
        //pose correction
        Selector selector;
        GLRenderer* renderer = nullptr;
        Image* rendered_depth = 0;
        Image* rendered_image = 0;
        Image* request_image = 0;
        float request_distance;
        bool request_newprojection;
        std::vector<glm::mat4> request_matrix;
        //scan preview
        long frame_index;
        std::unordered_map<GridIndex, int, GridIndexHasher> preview_start;
    };
}
#endif