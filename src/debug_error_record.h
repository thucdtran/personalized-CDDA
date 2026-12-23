#pragma once
#ifndef CATA_SRC_DEBUG_ERROR_RECORD_H
#define CATA_SRC_DEBUG_ERROR_RECORD_H

#include <cstdint>
#include <string>
#include <vector>

/**
 * Recording the errors a piece of work reports, so they can be reported again later
 * without doing the work (load_cache: the verification stamp).  Kept out of debug.h so
 * that header stays unchanged.
 */
namespace debug_error_record
{

/** One debugmsg, as passed to realDebugmsg(). */
struct debugmsg_entry {
    std::string filename;
    std::string line;
    std::string funcname;
    std::string text;

    bool operator==( const debugmsg_entry &o ) const {
        return filename == o.filename && line == o.line && funcname == o.funcname && text == o.text;
    }
};

/**
 * While alive, records every error reported on the thread that created it: each
 * debugmsg (in order), and whether any other error was logged (a direct
 * DebugLog( D_ERROR, ... ) line, whose text can't be recorded).  Not nestable.
 */
class recorder
{
    public:
        recorder();
        ~recorder();
        recorder( const recorder & ) = delete;
        recorder &operator=( const recorder & ) = delete;

        std::vector<debugmsg_entry> debugmsgs;
        /** An error was logged other than through debugmsg: it can't be replayed. */
        bool unreplayable = false;
};

/**
 * While alive on the thread that created it, the debugmsg pop-ups that thread would
 * show are collected instead (everything else about a debugmsg is unchanged: it is
 * logged, recorded, counted, captured in tests).  show() shows them, in order, as
 * they would have been; drop() forgets them.  Whatever is left is shown when it goes
 * out of scope.  An inner one while another is alive collects nothing.
 */
class deferred_prompts
{
    public:
        deferred_prompts();
        ~deferred_prompts();
        deferred_prompts( const deferred_prompts & ) = delete;
        deferred_prompts &operator=( const deferred_prompts & ) = delete;

        /** Stop collecting (later pop-ups show at once). */
        void stop();
        bool empty() const {
            return prompts.empty();
        }
        size_t size() const {
            return prompts.size();
        }
        void show();
        void drop();
        /**
         * Keep only the first pop-up from each source line (debugmsg site), noting on
         * it how many more were collected; the "excessive repetition" ones go too.
         * Everything stays in debug.log.  Used for a save load, where one bad spot
         * can raise the same error dozens of times.
         */
        void collapse_per_site();

        struct prompt {
            debugmsg_entry msg;
            bool forced = false;
        };
        std::vector<prompt> prompts;
    private:
        bool active = false;
};

/**
 * While alive on a helper thread: debugmsgs are only recorded (by a recorder on this
 * thread), not logged, captured or shown, and log lines are kept (log()) instead of
 * written to the log file, so the main thread can report both later (replay(),
 * log_to_file()).
 */
class record_only_scope
{
    public:
        record_only_scope();
        ~record_only_scope();
        record_only_scope( const record_only_scope & ) = delete;
        record_only_scope &operator=( const record_only_scope & ) = delete;
        /** The log lines written on this thread so far in this scope. */
        std::string log() const;
};
/** Write log lines collected on a helper thread to the log file. */
void log_to_file( const std::string &lines );
/** The recorder on this thread, if any, notes an error it can't replay. */
void mark_unreplayable();

/** Report @p entries again, in order, exactly as realDebugmsg() did the first time. */
void replay( const std::vector<debugmsg_entry> &entries );

/** Errors (debugmsg or D_ERROR log lines) reported on this thread so far. */
uint64_t thread_error_count();

} // namespace debug_error_record

#endif // CATA_SRC_DEBUG_ERROR_RECORD_H
