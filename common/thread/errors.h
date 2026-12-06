#ifndef THREAD_ERRORS_H
#define THREAD_ERRORS_H

#include <cstdio>
#include <ctime>
#include <mutex>
#include <string>

#include <gl/opengl.h>

namespace oc {

    /**
     * Native errors that Java should hear about (review finding C3).
     *
     * The code used to call exit(EXIT_SUCCESS) on any Tango3DR error, so the app
     * vanished with status 0 and no message. Call Errors::Report instead and carry on
     * (skip the frame or block, return false): the error is logged at once, shown in
     * the scan / post-processing status line for 10 s (JNI.getEvent adds
     * "ERROR <what> (<code>)" on its own line after the event text, from Recent), and
     * Java can read and clear the last one with JNI.takeError().
     *
     * Header-only so every module (and the Linux tools) can use it without build changes.
     */
    class Errors {
    public:
        /** Records an error. what: short ASCII name of the failed call. */
        static void Report(const char* what, int code) {
            char buffer[256];
            snprintf(buffer, sizeof(buffer), "ERROR %s (%d)", what, code);
            LOGE("%s", buffer);
            State& s = Get();
            std::lock_guard<std::mutex> lock(s.mutex);
            s.last = buffer;
            s.when = time(nullptr);
            s.count++;
        }

        /** The last error if it was reported less than `seconds` ago, else "". */
        static std::string Recent(int seconds) {
            State& s = Get();
            std::lock_guard<std::mutex> lock(s.mutex);
            if (s.last.empty() || (time(nullptr) - s.when > seconds))
                return "";
            return s.last;
        }

        /** Returns the last error and clears it ("" if there was none). */
        static std::string Take() {
            State& s = Get();
            std::lock_guard<std::mutex> lock(s.mutex);
            std::string output = s.last;
            s.last.clear();
            return output;
        }

        /** Number of errors reported since the process started. */
        static int Count() {
            State& s = Get();
            std::lock_guard<std::mutex> lock(s.mutex);
            return s.count;
        }

    private:
        struct State {
            std::mutex mutex;
            std::string last;
            time_t when = 0;
            int count = 0;
        };

        // Allocated once and never destroyed: errors may be reported from worker
        // threads while System.exit runs static destructors.
        static State& Get() {
            static State* state = new State();
            return *state;
        }
    };
}

#endif
