#include <thread/worker.h>

#include <exception>

#include <gl/opengl.h>

namespace oc {

    void FrameToken::Acquire() {
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait(lock, [this] { return !taken_; });
        taken_ = true;
    }

    bool FrameToken::TryAcquire() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (taken_)
            return false;
        taken_ = true;
        return true;
    }

    void FrameToken::Release() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            taken_ = false;
        }
        cv_.notify_one();
    }

    Worker::Worker(const char* name, size_t capacity) : name_(name), capacity_(capacity) {}

    bool Worker::Post(std::function<void()> job) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (queue_.size() + running_ >= capacity_) {
            LOGI("%s: queue full, job dropped", name_.c_str());
            return false;
        }
        if (!StartLocked())
            return false;
        queue_.push_back(std::move(job));
        cv_.notify_one();
        return true;
    }

    bool Worker::PostWait(std::function<void()> job) {
        std::unique_lock<std::mutex> lock(mutex_);
        if (!StartLocked())
            return false;
        done_cv_.wait(lock, [this] { return queue_.size() + running_ < capacity_; });
        queue_.push_back(std::move(job));
        cv_.notify_one();
        return true;
    }

    void Worker::WaitIdle() {
        std::unique_lock<std::mutex> lock(mutex_);
        if (started_ && pthread_equal(thread_, pthread_self()))
            return;
        done_cv_.wait(lock, [this] { return queue_.empty() && (running_ == 0); });
    }

    bool Worker::StartLocked() {
        if (started_)
            return true;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        int ret = pthread_create(&thread_, &attr, &Worker::Main, this);
        pthread_attr_destroy(&attr);
        if (ret != 0) {
            LOGE("%s: pthread_create failed (%d), job dropped", name_.c_str(), ret);
            return false;
        }
        pthread_setname_np(thread_, name_.substr(0, 15).c_str());
        started_ = true;
        return true;
    }

    bool Worker::IsWorkerThread() {
        std::lock_guard<std::mutex> lock(mutex_);
        return started_ && pthread_equal(thread_, pthread_self());
    }

    size_t Worker::Pending() {
        std::lock_guard<std::mutex> lock(mutex_);
        return queue_.size() + running_;
    }

    void* Worker::Main(void* self) {
        static_cast<Worker*>(self)->Run();
        return nullptr;
    }

    void Worker::Run() {
        while (true) {
            std::function<void()> job;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                cv_.wait(lock, [this] { return !queue_.empty(); });
                job = std::move(queue_.front());
                queue_.pop_front();
                running_++;
            }
            try {
                job();
            } catch (const std::exception& e) {
                LOGE("%s: job threw %s", name_.c_str(), e.what());
            } catch (...) {
                LOGE("%s: job threw an unknown exception", name_.c_str());
            }
            {
                std::lock_guard<std::mutex> lock(mutex_);
                running_--;
            }
            done_cv_.notify_all();
        }
    }
}
