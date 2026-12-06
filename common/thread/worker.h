#ifndef THREAD_WORKER_H
#define THREAD_WORKER_H

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>

#include <pthread.h>

namespace oc {

    /**
     * A token that one thread takes and any thread may give back (a binary semaphore).
     *
     * The live scan hands each frame to the reconstruction worker together with the
     * right to touch the shared frame state: the GL thread takes the token, fills the
     * frame fields and posts a job; the worker gives the token back when the job ends.
     * A std::mutex cannot be used for this, because unlocking a std::mutex from a
     * thread that does not own it is undefined behaviour (review finding C1).
     *
     * Everyone else (save, texturize, undo, UI calls) takes and gives back the token on
     * one thread, so it also works as the plain "reconstruction busy" lock it was before.
     */
    class FrameToken {
    public:
        /** Blocks until the token is free, then takes it. */
        void Acquire();
        /** Takes the token if it is free; never blocks. */
        bool TryAcquire();
        /** Gives the token back; allowed from any thread. */
        void Release();

    private:
        std::mutex mutex_;
        std::condition_variable cv_;
        bool taken_ = false;
    };

    /**
     * One long-lived thread that runs jobs from a bounded queue (review finding C2:
     * the old code created a pthread for every frame and detached the wrong one).
     *
     * The thread starts on the first Post and then lives as long as the process. It is
     * detached and the object is never destroyed on purpose: the app ends its process
     * with System.exit between screens, which runs static destructors while other
     * threads may still be inside a job; destroying a condition variable that a thread
     * waits on is undefined behaviour, and joining at exit could block or deadlock.
     */
    class Worker {
    public:
        Worker(const char* name, size_t capacity);

        /** Queues a job. Returns false (and does not queue) if the queue is full or
         *  the thread cannot be started; the caller then drops the frame. */
        bool Post(std::function<void()> job);

        /** Queues a job, waiting while the queue is full (back-pressure). Returns false
         *  only if the thread cannot be started. Never call it from this worker. */
        bool PostWait(std::function<void()> job);

        /** Blocks until every queued job has finished. Returns at once on this worker. */
        void WaitIdle();

        /** True when called from this worker's thread. */
        bool IsWorkerThread();

        /** Number of jobs that are queued or running. */
        size_t Pending();

    private:
        Worker(const Worker&) = delete;
        Worker& operator=(const Worker&) = delete;

        static void* Main(void* self);
        void Run();
        /** Starts the thread if needed; call with mutex_ held. */
        bool StartLocked();

        std::string name_;
        size_t capacity_;
        std::mutex mutex_;
        std::condition_variable cv_;
        std::condition_variable done_cv_;   // a job finished (room in the queue / idle)
        std::deque<std::function<void()> > queue_;
        size_t running_ = 0;
        bool started_ = false;
        pthread_t thread_;
    };
}

#endif
